// The team job "forward runner", 0x91C9C0 Pes6AiJob_ForwardRunner (training_free overlay, list 2 phase DC..E0 of the team
// jobs, docs/GAME_AI.md section 11.1). It decides which player of the team with the ball makes the forward run
// (decision 15) and writes his id into the result byte 0xCB5309 + side (0 = nobody).
//
// How it decides (one step per function below):
//   1. gate        : open play (the keeper does not hold the ball), the ball in play (0xA07B40) and the tick counter
//                    0xCB52C8 at least 0x5926EC (a frames-to-ticks entry); otherwise the result bytes 0xCB5309/0A/18 are cleared.
//   2. first man   : the team with the ball's first outfield record; no run while his zone test (0x98F750) says
//                    "deep in his own corner", nor while enough men of the side already pass the run test (0x98F8D0, at
//                    least max(level, 2)), nor while the side is busy with another order (0x9051D0(side, 15)).
//   3. current man : the runner already chosen keeps the job (decision 15 = leave everything as it is); a runner whose
//                    team flag 0x591E67 is 1 (team without the ball) is dropped.
//   4. the carrier : the man on the ball (0x591E4C), if his role is 1..7 or 10..14 and the team level 0x591EEE >= 2,
//                    runs forward himself by his "arrow" class (0x90B980) and his abilities +0x81 / +0x6A and dice.
//   5. candidates  : the 11 men of the first man's list (+0x1B4 + 11 * side), the first one that passes the role and
//                    dice gates becomes the runner (see candidate()).
// Conventions: headings are 16-bit angles (value * 360 / 65536 degrees), distances in 1/256 m; the level 0..4 is the
// team's attack/defence level 0x591EEE. The function is resumable: every call goes through the table with its own
// original call site (PES6_CALL) and every taken backward branch of the original is a PES6_BACK (32 cycles and a
// possible stop). Every register the original leaves (also the 128-bit halves, HI/LO, FPU registers and FCR31) is left
// the same: the instructions' register effects are written with the small Cpu helpers (named after the instructions),
// the game logic around them.
#include "game_types.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data. Read through lui/offset pairs, kept as such because the registers must end as the game leaves them:
        //   0x58E5B0 + 0x240 * (id % 23, 255 -> 1)  the match players' records
        //   0x592980 + 0x6900 * team + 0x348 * slot  the squad ability bytes (+0x6A, +0x81, +0x82, +0x8C)
        //   0x591EEE + team                          the team's attack/defence level 0..4
        //   0x591E67 + team                          the team does not have the ball
        //   0x591E4C                                 the id of the player on the ball (0 = nobody)
        //   0x591E4F + 2 * side (+1)                 the side's first and second man to the ball
        //   0x591F14                                 the keeper holds the ball (not open play)
        //   0xCB52C8 / 0x5926EC                      the tick counter and the job's gate on it
        //   0x591DCD                                 the match period (0 = first half)
        //   0x591A90 + 0x8B * team + 6               a slot byte of the team's line-up
        //   *(0xCB3300) + 8 + 0x2F4 * team           the goals of the team (s16)
        //   0xCB5309 + side                          the result: the forward runner's id (decision 15); 0xCB5318 is
        //                                            cleared with it when the gate is closed
        constexpr uint32_t kBallPtr = 0x003E7574u;        // *(gp - 0x7DFC): the ball object (+0x18 z)
        constexpr uint32_t kJumpCarrier = 0x0092E690u;    // by the carrier's role 0..14: continue (0x91CC14) or skip
        constexpr uint32_t kJumpArrow = 0x0092E670u;      // by the strength index 0..5: how many coin flips 0..3 (0x91CDF0..)
        constexpr uint32_t kJumpRole = 0x0092E610u;       // by the candidate's role 0..23: the gate group
        constexpr uint32_t kJumpDice = 0x0092E5F0u;       // by the final score 0..7: the roll 1 in 10 / 8 / 4
        constexpr uint32_t kCarrierRun = 0x0091CC14u, kSkipCarrier = 0x0091CE3Cu;
        constexpr uint32_t kFlipsThree = 0x0091CDF0u, kFlipsTwo = 0x0091CE00u, kFlipsOne = 0x0091CE10u;
        constexpr uint32_t kGroupForward = 0x0091D398u, kGroupDefender = 0x0091D550u, kGroupMidfield = 0x0091D618u,
                           kGroupSweeper = 0x0091D7F4u, kGroupFullBack = 0x0091D830u, kGroupStopper = 0x0091D90Cu,
                           kGroupSkip = 0x0091DACCu;
        constexpr uint32_t kRoll10 = 0x0091DA70u, kRoll8 = 0x0091DA88u, kRoll4 = 0x0091DAA0u;
        // the player record
        constexpr uint32_t kId = 0x00u, kRole = 0x10u, kSlot = 0x11u, kTeam = 0x12u, kSide = 0x13u, kHeading = 0x14u,
                           kZ = 0xE8u, kDecision = 0x1DDu, kRunList = 0x1B4u;
        // the squad ability bytes
        constexpr uint32_t kAbility6A = 0x6Au, kAbility81 = 0x81u, kAbility82 = 0x82u, kAbility8C = 0x8Cu;
        constexpr uint32_t kFrame = 0x90u;                // ra +0x80, s0..s7 as quadwords +0..+0x70
        constexpr uint8_t kRunDecision = 15u;             // the decision of a forward run

        // the functions it calls
        constexpr uint32_t fnInPlay = 0xA07B40u;          // Pes6Match_IsBallInPlay
        constexpr uint32_t fnFirstOutfield = 0x98EC40u;   // (0: the team with the ball): its first outfield record
        constexpr uint32_t fnCornerZone = 0x98F750u;      // Pes6Player_TestPitchZoneC (a0 = the record)
        constexpr uint32_t fnCountPassing = 0x98F8D0u;    // Pes6Match_CountSquadPlayersPassing (side, side)
        constexpr uint32_t fnSideBusy = 0x9051D0u;        // (side, 15): the side is busy with another order
        constexpr uint32_t fnArrowClass = 0x90B980u;      // (p): the +0x1DC arrow class (0..7, 255)
        constexpr uint32_t fnRescale = 0x288670u;         // (v, base): (v - base) * 100 / (100 - base)
        constexpr uint32_t fnRandom = 0xBBB8C0u;          // Pes6Random_Below(n)
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;         // Pes6Player_IsOnPitch
        constexpr uint32_t fnNoVeto = 0x905170u;          // (p): empty leaf
        constexpr uint32_t fnKeen = 0x9041F0u;            // (p): the keenness dice (+0x1CA)
        constexpr uint32_t fnAttackerClass = 0x90B8B0u;   // (p, 0): 0 / 1 / 2 [?]
        constexpr uint32_t fnTeamClass = 0x90B990u;       // (p): 0..2 [?]
        constexpr uint32_t fnPartner = 0x914890u;         // (id, 9 / 8): the partner on the other flank
        constexpr uint32_t fnOnARun = 0x904AF0u;          // (p): he is on a run or at a set piece
        constexpr uint32_t fnMidpointAttacking = 0x98F530u; // Pes6Ai_IsPlayMidpointInAttackingHalf (p)

        enum : int
        {
            zero = 0, at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20,
            s5 = 21, s6 = 22, s7 = 23, spr = 29, ra = 31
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
            void lh(int r, uint32_t a) { s32(r, uint32_t(int32_t(int16_t(g.read<uint16_t>(a))))); }
            void lw(int r, uint32_t a) { s32(r, g.read<uint32_t>(a)); }
            void sb(uint32_t a, uint8_t v) { g.write<uint8_t>(a, v); }
            void lwc1(int f, uint32_t a) { c->f[f] = g.read<float>(a); }
            void li(int r, int32_t v) { s32(r, uint32_t(v)); }           // addiu rd, zero, imm
            void dli(int r, int32_t v) { u64(r, uint64_t(int64_t(v))); } // daddiu rd, zero, imm
            void lui(int r, uint32_t imm) { s32(r, imm << 16); }
            void move(int r, int s) { u64(r, (*this)(s)); }              // daddu rd, rs, zero
            void addiu(int r, int s, int32_t imm) { s32(r, u32(s) + uint32_t(imm)); }
            void addu(int r, int a, int b) { s32(r, u32(a) + u32(b)); }
            void subu(int r, int a, int b) { s32(r, u32(a) - u32(b)); }
            void sll(int r, int s, int n) { s32(r, u32(s) << n); }
            void srl(int r, int s, int n) { s32(r, u32(s) >> n); }
            void sra(int r, int s, int n) { s32(r, uint32_t(SRA32(int32_t(u32(s)), n))); }
            void andi(int r, int s, uint16_t m) { u64(r, (*this)(s) & m); }
            void ori(int r, int s, uint16_t m) { u64(r, (*this)(s) | m); }
            void xori(int r, int s, uint16_t m) { u64(r, (*this)(s) ^ m); }
            void slti(int r, int s, int32_t imm) { u64(r, s64(s) < int64_t(imm) ? 1u : 0u); }
            void sltiu(int r, int s, int32_t imm) { u64(r, (*this)(s) < uint64_t(int64_t(imm)) ? 1u : 0u); }
            void slt(int r, int a, int b) { u64(r, s64(a) < s64(b) ? 1u : 0u); }
            // mult rd, rs, rt (rd = $zero: only HI/LO)
            void mult(int rd, int rs, int rt)
            {
                const int64_t result = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(result)));
                c->hi = uint64_t(int64_t(int32_t(result >> 32)));
                if (rd != zero)
                    s32(rd, uint32_t(result));
            }
            void mfhi(int r) { u64(r, c->hi); }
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
            void cvtsw(int fd, int fs)
            {
                int32_t t;
                std::memcpy(&t, &c->f[fs], 4);
                c->f[fd] = FPU_CVT_S_W(t);
            }
            void mul(int fd, int a, int b) { c->f[fd] = FPU_MUL_S(c->f[a], c->f[b]); }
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
        };

        // what a step tells its caller
        enum class Flow
        {
            Stop, // a call or a backward branch stopped: return Resumed, the original continues from ctx->pc
            Done, // leave by the epilogue (0x91DBFC)
            Go    // carry on with the next step / the next candidate
        };

#define PES6_CALL(target, site, stopValue)                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return stopValue;                                                                                          \
    } while (0)
#define PES6_BACK(branchPc, head, stopValue)                                                                           \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return stopValue;                                                                                          \
    } while (0)

        struct Fwd
        {
            Guest &g;
            R5900Context *c;
            Cpu R;
            uint32_t sp;

            // the verdict of a candidate's role gate
            enum class Verdict
            {
                Stop,
                Skip, // next candidate (0x91DACC)
                Roll  // the final dice (0x91D95C)
            };

            // ---- small blocks of the original that come back several times
            // the result byte of the side of the record in s0 is cleared (lbu a0 side; v1 = 0xCB5309 + side; sb zero)
            void clearRunnerOf(int rec)
            {
                R.lbu(a0, R.u32(rec) + kSide);
                R.lui(v1, 0xCB);
                R.addiu(v1, v1, 0x5309);
                R.addu(v1, v1, a0);
                R.sb(R.u32(v1), 0);
            }
            // the runner is the player in `rec`: result[side] = his id (lbu a0 side; lbu a1 id; sb)
            void setRunner(int rec)
            {
                R.lbu(a0, R.u32(rec) + kSide);
                R.lui(v1, 0xCB);
                R.lbu(a1, R.u32(rec) + kId);
                R.addiu(v1, v1, 0x5309);
                R.addu(v1, v1, a0);
                R.sb(R.u32(v1), uint8_t(R.u32(a1)));
            }
            // id (already in `idReg`, tmp = 0xFF compared) -> index = id % 23, 255 -> 1, into dst
            void indexOfId(int idReg, int tmp, int dst)
            {
                R.li(tmp, 0xFF);
                if (R(idReg) == R(tmp))
                    R.li(dst, 1);
                else
                {
                    R.li(tmp, 0x17);
                    R.modulo(dst, idReg, tmp);
                }
            }
            // the game's squad-ability read for the player `rec`: team * 0x6900 + slot * 0x348 (the shift-and-subtract
            // multiplies), byte `off`, masked with 0x7F and rescaled above `base` by 0x288670; result in v0
            bool ability(int rec, uint32_t off, uint32_t base, uint32_t site)
            {
                R.lbu(a2, R.u32(rec) + kTeam);
                R.lui(a0, 0x59);
                R.lbu(v1, R.u32(rec) + kSlot);
                R.addiu(a0, a0, 0x2980);
                R.li(a1, int32_t(base));
                R.sll(v0, a2, 4);
                R.subu(a2, v0, a2);
                R.sll(v0, v1, 4);
                R.subu(v1, v0, v1);
                R.sll(v0, a2, 3);
                R.subu(a2, v0, a2);
                R.sll(v0, v1, 3);
                R.subu(v0, v0, v1);
                R.sll(v1, a2, 8);
                R.sll(v0, v0, 3);
                R.addu(v1, a0, v1);
                R.addu(v0, v0, v1);
                R.lbu(v0, R.u32(v0) + off);
                R.andi(a0, v0, 0x7F);
                PES6_CALL(fnRescale, site, false);
                return true;
            }
            // +0x82 of the slot in a0 for the team in `team` (s0 or a1), rescaled above 60
            bool ability82(int team, uint32_t site)
            {
                R.sll(v0, team, 4);
                R.andi(v1, a0, 0xFF);
                R.subu(a2, v0, team);
                R.lui(a0, 0x59);
                R.sll(v0, v1, 4);
                R.sll(a1, a2, 3);
                R.subu(v1, v0, v1);
                R.subu(a1, a1, a2);
                R.sll(v0, v1, 3);
                R.addiu(a0, a0, 0x2980);
                R.sll(a1, a1, 8);
                R.subu(v0, v0, v1);
                R.addu(a0, a0, a1);
                R.sll(v0, v0, 3);
                R.addu(v0, v0, a0);
                R.li(a1, 0x3C);
                R.lbu(v0, R.u32(v0) + kAbility82);
                R.andi(a0, v0, 0x7F);
                PES6_CALL(fnRescale, site, false);
                return true;
            }
            // v / 2 toward zero into `dst` (bgez; sra; addiu 1; sra) as the game writes it
            void halfOfV0(int dst)
            {
                R.sra(dst, v0, 1);
                if (R.s64(v0) < 0)
                {
                    R.addiu(v1, v0, 1);
                    R.sra(dst, v1, 1);
                }
            }
            // v0 / 10 (mult 0x66666667; mfhi; sra n; + sign) as the game writes it; `sign` gets v0 >> 31
            void tenthSetup(int signReg)
            {
                R.lui(v1, 0x6666);
                R.ori(v1, v1, 0x6667);
                R.mult(zero, v1, v0);
                R.srl(signReg, v0, 31);
            }

            // ---- 1. the gate (0x91C9EC): true = the job runs. Otherwise the result bytes are cleared.
            Flow gate()
            {
                // the first test of open play: the keeper does not hold the ball
                if (R.lbu(v1, 0x00591F14u) == 0u)
                {
                    PES6_CALL(fnInPlay, 0x0091CA24u, Flow::Stop);
                    if (R(v0) == 0u)
                    {
                        R.u64(v1, 0);
                        PES6_BACK(0x0091CA34u, 0x0091C9FCu, Flow::Stop);
                    }
                    else
                    {
                        // the tick counter against the job's gate
                        R.lui(a0, 0xCB);
                        R.lui(v1, 0x59);
                        R.lbu(a0, R.u32(a0) + 0x52C8u);
                        R.lbu(v1, R.u32(v1) + 0x26ECu);
                        R.slt(at, a0, v1);
                        if (R(at) != 0u)
                        {
                            R.u64(v1, 0);
                            PES6_BACK(0x0091CA58u, 0x0091C9FCu, Flow::Stop);
                        }
                        else
                        {
                            R.dli(v1, 1);
                            PES6_BACK(0x0091CA60u, 0x0091C9FCu, Flow::Stop);
                        }
                    }
                }
                else
                    R.u64(v1, 0); // (the keeper holds the ball: falls through to the same test)
                R.andi(v1, v1, 0xFF);
                if (R(v1) != 0u)
                    return Flow::Go;
                // closed: nobody runs
                R.lui(v1, 0xCB);
                R.lui(a0, 0xCB);
                R.sb(R.u32(v1) + 0x5318u, 0);
                R.lui(v1, 0xCB);
                R.sb(R.u32(a0) + 0x5309u, 0);
                R.sb(R.u32(v1) + 0x530Au, 0);
                return Flow::Done;
            }

            // ---- 2. the first man of the team with the ball (0x91CA68)
            Flow firstMan()
            {
                R.u64(a0, 0);
                PES6_CALL(fnFirstOutfield, 0x0091CA68u, Flow::Stop);
                R.move(s0, v0);
                R.move(a0, s0);
                PES6_CALL(fnCornerZone, 0x0091CA74u, Flow::Stop);
                if (R(v0) != 0u) // deep in his own corner: no run
                {
                    clearRunnerOf(s0);
                    return Flow::Done;
                }
                // the level, at least 2: that many men "passing" are enough
                R.lbu(v1, R.u32(s0) + kTeam);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, 0x1EEE);
                R.addu(v0, v0, v1);
                R.lbu(s1, R.u32(v0));
                R.slti(at, s1, 2);
                if (R(at) != 0u)
                    R.dli(s1, 2);
                R.lbu(a0, R.u32(s0) + kSide);
                R.move(a1, a0);
                PES6_CALL(fnCountPassing, 0x0091CAACu, Flow::Stop);
                R.andi(v1, s1, 0xFF);
                R.andi(a0, v0, 0xFF);
                R.slt(v1, a0, v1);
                if (R(v1) == 0u)
                {
                    clearRunnerOf(s0);
                    return Flow::Done;
                }
                R.lbu(a0, R.u32(s0) + kSide);
                R.li(a1, 0xF);
                PES6_CALL(fnSideBusy, 0x0091CAFCu, Flow::Stop);
                if (R(v0) != 0u) // the side is busy with another order: nothing changes
                    return Flow::Done;
                return Flow::Go;
            }

            // ---- 3. the runner chosen earlier (0x91CB0C)
            Flow currentRunner()
            {
                R.lbu(a0, R.u32(s0) + kSide);
                R.lui(v1, 0xCB);
                R.addiu(v1, v1, 0x5309);
                R.addu(v1, v1, a0);
                R.lbu(v1, R.u32(v1));
                if (R(v1) == 0u) // nobody yet
                    return Flow::Go;
                R.andi(a0, v1, 0xFF);
                indexOfId(a0, v1, a0);
                R.sll(v1, a0, 3);
                R.lui(a1, 0x59);
                R.addu(v1, v1, a0);
                R.addiu(a1, a1, -0x1A50);
                R.sll(a2, v1, 6);
                R.lui(a0, 0x59);
                R.addu(s0, a1, a2);
                R.addiu(a0, a0, 0x1E67);
                R.lbu(a1, R.u32(s0) + kTeam);
                R.li(v1, 1);
                R.addu(a0, a0, a1);
                R.lbu(a0, R.u32(a0));
                if (R(a0) == R(v1)) // his team no longer has the ball: the run is cancelled
                {
                    clearRunnerOf(s0);
                    PES6_BACK(0x0091DAF8u, 0x0091CB88u, Flow::Stop);
                }
                R.lbu(a0, R.u32(s0) + kDecision);
                R.li(v1, kRunDecision);
                if (R(a0) == R(v1)) // he is on his forward run: keep it
                    return Flow::Done;
                return Flow::Go;
            }

            // ---- 4. the man on the ball runs forward himself (0x91CB98); Go = on to the candidates
            Flow carrierRuns()
            {
                R.lui(v1, 0x59);
                R.lbu(v1, R.u32(v1) + 0x1E4Cu);
                if (R(v1) == 0u) // nobody on the ball
                    return Flow::Go;
                R.andi(a0, v1, 0xFF);
                indexOfId(a0, v1, a1);
                R.sll(a0, a1, 3);
                R.lui(v1, 0x59);
                R.addu(a0, a0, a1);
                R.addiu(v1, v1, -0x1A50);
                R.sll(a0, a0, 6);
                R.addu(s0, v1, a0);
                R.lbu(v1, R.u32(s0) + kRole);
                R.sltiu(at, v1, 0xF);
                if (R(at) == 0u)
                    return Flow::Go;
                R.lui(a0, 0x93);
                R.sll(v1, v1, 2);
                R.addiu(a0, a0, -0x1970);
                R.addu(v1, v1, a0);
                R.lw(v1, R.u32(v1));
                if (R.u32(v1) != kCarrierRun) // goalkeeper and full-backs do not run
                    return Flow::Go;
                // the team level must be at least 2
                R.lbu(a0, R.u32(s0) + kTeam);
                R.lui(v1, 0x59);
                R.addiu(v1, v1, 0x1EEE);
                R.addu(v1, v1, a0);
                R.lbu(v1, R.u32(v1));
                R.slti(v1, v1, 2);
                if (R(v1) != 0u)
                    return Flow::Go;
                R.move(a0, s0);
                PES6_CALL(fnArrowClass, 0x0091CC34u, Flow::Stop);
                R.andi(a0, v0, 0xFF);
                // the arrow class: 5 / 3 / 4 run on the strong path, 255 / 6 / 2 and the unknown ones need the dice first,
                // 7 / 1 / 0 do not run
                static constexpr struct
                {
                    int32_t cls;
                    int kind; // 0 strong, 1 dice, 2 none
                } kClasses[] = {{5, 0}, {3, 0}, {4, 0}, {0xFF, 1}, {6, 1}, {2, 1}, {7, 2}, {1, 2}};
                int kind = -1;
                for (const auto &k : kClasses)
                {
                    R.li(v1, k.cls);
                    if (R(a0) == R(v1))
                    {
                        kind = k.kind;
                        break;
                    }
                }
                if (kind < 0)
                {
                    if (R(a0) == 0u)
                        kind = 2;
                    else
                        kind = 1;
                }
                if (kind == 2)
                    return Flow::Go;
                if (kind == 1)
                {
                    // the dice: 1 in (15 - level - attack / 10) where the attack is +0x81 rescaled above 40
                    if (!ability(s0, kAbility81, 0x28, 0x0091CCF0u))
                        return Flow::Stop;
                    tenthSetup(a2);
                    R.mfhi(a1);
                    R.lbu(a0, R.u32(s0) + kTeam);
                    R.lui(v1, 0x59);
                    R.li(v0, 0xF);
                    R.addiu(v1, v1, 0x1EEE);
                    R.sra(a1, a1, 2);
                    R.addu(a1, a1, a2);
                    R.addu(v1, v1, a0);
                    R.lbu(v1, R.u32(v1));
                    R.subu(v0, v0, v1);
                    R.subu(a0, v0, a1);
                    PES6_CALL(fnRandom, 0x0091CD34u, Flow::Stop);
                    if (R(v0) != 0u)
                        return Flow::Go;
                }
                // the strong path: the finishing ability +0x6A (rescaled above 20) / 10 plus 2 for a role 5 picks the
                // number of coin flips (3, 2, 1 or none); all of them must come up 0
                if (!ability(s0, kAbility6A, 0x14, 0x0091CD8Cu))
                    return Flow::Stop;
                tenthSetup(a1);
                R.mfhi(a0);
                R.lbu(v1, R.u32(s0) + kRole);
                R.sra(a0, a0, 2);
                R.addu(a0, a0, a1);
                R.xori(v1, v1, 0x5);
                R.sltiu(v1, v1, 1);
                R.sll(v1, v1, 1);
                R.addu(v1, v1, a0);
                R.sltiu(at, v1, 6);
                uint32_t entry = 0; // 0: all three flips, 1: two, 2: one, 3: none (assign)
                if (R(at) != 0u)
                {
                    R.lui(a0, 0x93);
                    R.sll(v1, v1, 2);
                    R.addiu(a0, a0, -0x1990);
                    R.addu(v1, v1, a0);
                    R.lw(v1, R.u32(v1));
                    switch (R.u32(v1))
                    {
                    case kFlipsThree: entry = 0; break;
                    case kFlipsTwo: entry = 1; break;
                    case kFlipsOne: entry = 2; break;
                    default: return Flow::Go; // 0x91CE3C
                    }
                }
                else
                    entry = 3;
                static constexpr uint32_t kSites[3] = {0x0091CDF0u, 0x0091CE00u, 0x0091CE10u};
                for (uint32_t i = entry; i < 3; ++i)
                {
                    R.li(a0, 2);
                    PES6_CALL(fnRandom, kSites[i], Flow::Stop);
                    if (R(v0) != 0u)
                        return Flow::Go;
                }
                setRunner(s0); // he runs: result[side] = his id
                return Flow::Done;
            }

            // ---- 5. the candidates: the men of the first man's list, one per visit (0x91CE3C)
            Flow candidates()
            {
                R.lbu(a1, R.u32(s0) + kSide);
                R.lui(a0, 0x59);
                R.addiu(a0, a0, 0x1E4F);
                R.li(v1, 0xFF);
                R.sll(a1, a1, 1);
                R.addu(a0, a0, a1);
                R.lbu(a0, R.u32(a0));
                if (R(a0) == R(v1))
                    R.li(a1, 1);
                else
                {
                    R.li(v1, 0x17);
                    R.modulo(a1, a0, v1);
                }
                R.sll(v1, a1, 3);
                R.lui(a0, 0x59);
                R.addu(v1, v1, a1);
                R.addiu(a0, a0, -0x1A50);
                R.sll(a1, v1, 6);
                R.u64(s5, 0);
                R.lui(v1, 0xCB);
                R.addu(s4, a0, a1);                  // the side's first man to the ball
                R.lw(s6, R.u32(v1) + 0x3300u);       // the score block
                R.lh(s1, R.u32(s4) + kHeading);      // his heading (the side of the pitch he faces)
                for (;;)
                {
                    const Flow f = candidate();
                    if (f == Flow::Stop)
                        return Flow::Stop;
                    if (f == Flow::Done)
                        return Flow::Done;
                    // 0x91DACC: the next candidate
                    R.addiu(v1, s5, 1);
                    R.andi(s5, v1, 0xFF);
                    R.slti(v1, s5, 0xB);
                    if (R(v1) == 0u)
                        return Flow::Go; // all eleven seen: nobody runs
                    PES6_BACK(0x0091DAD8u, 0x0091CEA0u, Flow::Stop);
                }
            }

            // ---- one candidate (0x91CEA0): Go = skip him, Done = he is the runner
            Flow candidate()
            {
                R.lbu(a2, R.u32(s4) + kSide);
                R.andi(a0, s5, 0xFF);
                R.li(v1, 0xFF);
                R.sll(a1, a2, 2);
                R.addu(a1, a1, a2);
                R.sll(a1, a1, 1);
                R.addu(a1, a1, a2);
                R.addu(a1, s4, a1);
                R.addu(a0, a1, a0);
                R.lbu(a0, R.u32(a0) + kRunList);
                if (R(a0) == R(v1)) // an empty entry
                    return Flow::Go;
                R.li(v1, 0x17); // (the second 0xFF test of the original can no longer match)
                R.modulo(a1, a0, v1);
                R.sll(a0, a1, 3);
                R.lui(v1, 0x59);
                R.addu(a0, a0, a1);
                R.addiu(v1, v1, -0x1A50);
                R.sll(a0, a0, 6);
                R.addu(s2, v1, a0);
                if (R(s2) == R(s4)) // not the first man himself
                    return Flow::Go;
                R.lbu(v1, R.u32(s2) + kRole);
                if (R(v1) == 0u) // not the goalkeeper
                    return Flow::Go;
                R.move(a0, s2);
                PES6_CALL(fnOnPitch, 0x0091CF1Cu, Flow::Stop);
                if (R(v0) == 0u) // on the pitch
                    return Flow::Go;
                // not one of his side's two men to the ball
                R.lbu(a1, R.u32(s2) + kSide);
                R.lui(v1, 0x59);
                R.addiu(v1, v1, 0x1E00);
                R.lbu(a0, R.u32(s2) + kId);
                R.sll(a1, a1, 1);
                R.addu(a1, v1, a1);
                R.lbu(v1, R.u32(a1) + 0x4F);
                if (R(a0) == R(v1))
                    return Flow::Go;
                R.lbu(v1, R.u32(a1) + 0x50);
                if (R(a0) == R(v1))
                    return Flow::Go;
                R.move(a0, s2);
                PES6_CALL(fnNoVeto, 0x0091CF5Cu, Flow::Stop);
                if (R(v0) != 0u)
                    return Flow::Go;
                R.move(a0, s2);
                PES6_CALL(fnKeen, 0x0091CF6Cu, Flow::Stop); // keenness dice
                R.andi(v1, v0, 0xFF);
                if (R(v1) == 0u)
                    return Flow::Go;
                // the side of the pitch: the candidate's z sign against the ball's
                R.lwc1(1, R.u32(s2) + kZ);
                R.mtc1(0, zero);
                if (R.clt(1, 0))
                    R.li(a0, -1);
                else
                    R.li(a0, 1);
                R.lw(v1, kBallPtr);
                R.mtc1(0, zero);
                R.lwc1(1, R.u32(v1) + 0x18u);
                if (R.clt(1, 0))
                    R.li(v1, -1);
                else
                    R.li(v1, 1);
                if (R(v1) != R(a0))
                {
                    // the other flank than the ball: a coin flip
                    R.li(a0, 2);
                    PES6_CALL(fnRandom, 0x0091DB00u, Flow::Stop);
                    if (R(v0) != 0u)
                    {
                        PES6_BACK(0x0091DB08u, 0x0091DACCu, Flow::Stop);
                        return Flow::Go;
                    }
                    R.lbu(a0, R.u32(s2) + kDecision);
                    PES6_BACK(0x0091DB10u, 0x0091CFD4u, Flow::Stop);
                }
                else
                    R.lbu(a0, R.u32(s2) + kDecision);
                // he must be in decision 8 (holding the position)
                R.li(v1, 8);
                if (R(a0) != R(v1))
                    return Flow::Go;
                R.move(a0, s2);
                PES6_CALL(fnArrowClass, 0x0091CFE0u, Flow::Stop);
                R.andi(a1, v0, 0xFF);
                const Flow classGate = arrowGate();
                if (classGate != Flow::Done)
                    return classGate;
                // passed the class gate (0x91D2D0): the team level, the period and the score decide the urgency in s3
                const Verdict v = roleGate();
                if (v == Verdict::Stop)
                    return Flow::Stop;
                if (v == Verdict::Skip)
                    return Flow::Go;
                return finalRoll();
            }

            // the +0x1DC arrow class of the candidate in a1: Go = skip, Done = passes. Classes 7, 1, 0 never run; 0xFF, 6
            // and 2 roll the rating dice (6 and 2 after a heading test); 5, 3 and 4 flip a coin (5 and 3 after a heading
            // test); any other class is skipped
            Flow arrowGate()
            {
                // the order of the tests is the original's, each one leaves its constant in v1 (a0 for the class 2)
                R.li(v1, 7);
                if (R(a1) == R(v1))
                    return Flow::Go;
                R.li(v1, 1);
                if (R(a1) == R(v1))
                    return Flow::Go;
                if (R(a1) == 0u)
                    return Flow::Go;
                R.li(v1, 0xFF);
                if (R(a1) == R(v1))
                    return ratingRoll(0x0091D294u, 0x0091D2C0u);
                R.li(v1, 6);
                if (R(a1) == R(v1))
                    return headingTest(true, 0x0091D208u, 0x0091D234u);
                R.li(a0, 2);
                if (R(a1) == R(a0))
                    return headingTest(false, 0x0091D158u, 0x0091D184u);
                R.li(v1, 4);
                if (R(a1) == R(v1))
                {
                    PES6_CALL(fnRandom, 0x0091D0D4u, Flow::Stop);
                    return R(v0) == 0u ? Flow::Done : Flow::Go;
                }
                R.li(v1, 5);
                if (R(a1) == R(v1))
                {
                    // class 5: the candidate lies on the side his first man is not facing (heading * z <= 0)
                    R.mtc1(1, s1);
                    R.lwc1(0, R.u32(s2) + kZ);
                    R.cvtsw(1, 1);
                    R.mul(1, 1, 0);
                    R.mtc1(0, zero);
                    if (!R.cle(1, 0))
                        return Flow::Go;
                    PES6_CALL(fnRandom, 0x0091D0BCu, Flow::Stop);
                    return R(v0) == 0u ? Flow::Done : Flow::Go;
                }
                R.li(v1, 3);
                if (R(a1) == R(v1))
                {
                    // class 3: the candidate is not on the side behind the first man's heading (heading * z >= 0)
                    R.mtc1(1, s1);
                    R.lwc1(0, R.u32(s2) + kZ);
                    R.cvtsw(1, 1);
                    R.mul(1, 1, 0);
                    R.mtc1(0, zero);
                    if (R.clt(1, 0))
                        return Flow::Go;
                    PES6_CALL(fnRandom, 0x0091D080u, Flow::Stop);
                    return R(v0) == 0u ? Flow::Done : Flow::Go;
                }
                return Flow::Go; // any other class: skip (0x91DAD0)
            }

            // classes 2 and 6: the heading test (2: heading * z >= 0, 6: heading * z <= 0), then the rating dice
            Flow headingTest(bool lessEqual, uint32_t ratingSite, uint32_t rollSite)
            {
                R.mtc1(1, s1);
                R.lwc1(0, R.u32(s2) + kZ);
                R.cvtsw(1, 1);
                R.mul(1, 1, 0);
                R.mtc1(0, zero);
                if (lessEqual)
                {
                    if (!R.cle(1, 0))
                        return Flow::Go;
                }
                else if (R.clt(1, 0))
                    return Flow::Go;
                return ratingRoll(ratingSite, rollSite);
            }

            // the attack rating +0x81 (rescaled above 40) / 20 lowers the dice: random(4 - rating / 20) must not be 0
            Flow ratingRoll(uint32_t ratingSite, uint32_t rollSite)
            {
                if (!ability(s2, kAbility81, 0x28, ratingSite))
                    return Flow::Stop;
                R.lui(v1, 0x6666);
                R.ori(v1, v1, 0x6667);
                R.mult(zero, v1, v0);
                R.srl(a0, v0, 31);
                R.mfhi(v1);
                R.li(v0, 4);
                R.sra(v1, v1, 3);
                R.addu(v1, v1, a0);
                R.subu(a0, v0, v1);
                PES6_CALL(fnRandom, rollSite, Flow::Stop);
                return R(v0) != 0u ? Flow::Done : Flow::Go;
            }

            // ---- the urgency and the role group (0x91D2D0 .. 0x91D390)
            Verdict roleGate()
            {
                R.lbu(s0, R.u32(s2) + kTeam);
                R.lui(v1, 0x59);
                R.addiu(v1, v1, 0x1E00);
                R.addu(v1, v1, s0);
                R.lbu(v1, R.u32(v1) + 0xEEu); // the team's level
                R.slti(a0, v1, 3);
                R.u64(s3, 0);
                bool scoreBonus = false;
                if (R(a0) == 0u)
                {
                    R.lbu(a0, R.u32(s2) + kRole);
                    R.slti(at, a0, 8);
                    if (R(at) != 0u)
                    {
                        R.lui(a0, 0x59);
                        R.lbu(a0, R.u32(a0) + 0x1DCDu); // second half or later
                        if (R(a0) != 0u)
                        {
                            // own goals against the other team's: behind, or ahead by 2 or more
                            R.xori(a1, s0, 1);
                            R.sll(a0, s0, 6);
                            R.andi(a3, a1, 0xFF);
                            R.subu(a1, a0, s0);
                            R.sll(a2, a3, 6);
                            R.sll(a0, a1, 2);
                            R.subu(a2, a2, a3);
                            R.subu(a0, a0, a1);
                            R.sll(a1, a2, 2);
                            R.sll(a0, a0, 2);
                            R.subu(a1, a1, a2);
                            R.addu(a0, s6, a0);
                            R.sll(a2, a1, 2);
                            R.lh(a1, R.u32(a0) + 8u);
                            R.addu(a0, s6, a2);
                            R.lh(a2, R.u32(a0) + 8u);
                            R.slt(a0, a1, a2);
                            if (R(a0) != 0u)
                                scoreBonus = true;
                            else
                            {
                                R.addiu(a0, a2, 2);
                                R.slt(at, a1, a0);
                                if (R(at) == 0u)
                                    scoreBonus = true;
                            }
                        }
                    }
                }
                if (scoreBonus)
                {
                    // the urgency from the candidate's squad byte +0x8C (its top 6 bits)
                    R.sll(a1, s0, 4);
                    R.lbu(a3, R.u32(s2) + kSlot);
                    R.subu(a2, a1, s0);
                    R.lui(a0, 0x59);
                    R.sll(a1, a2, 3);
                    R.addiu(a0, a0, 0x2980);
                    R.subu(a1, a1, a2);
                    R.sll(a1, a1, 8);
                    R.addu(a0, a0, a1);
                    R.sll(a1, a3, 4);
                    R.subu(a2, a1, a3);
                    R.sll(a1, a2, 3);
                    R.subu(a1, a1, a2);
                    R.sll(a1, a1, 3);
                    R.addu(a0, a1, a0);
                    R.lbu(a0, R.u32(a0) + kAbility8C);
                    R.u64(a0, R(a0) << (32 + 24));
                    R.u64(a0, R(a0) >> (32 + 26));
                    R.addiu(a2, a0, 0x94);
                    R.slti(a0, a2, 0xB4);
                    R.dli(s3, 2);
                    if (R(a0) != 0u)
                        PES6_BACK(0x0091DB68u, 0x0091D36Cu, Verdict::Stop);
                    else
                    {
                        R.li(a1, 0xB4);
                        R.lui(a0, 0x6666);
                        R.subu(a1, a1, a2);
                        R.ori(a0, a0, 0x6667);
                        R.mult(zero, a0, a1);
                        R.srl(a1, a1, 31);
                        R.mfhi(a0);
                        R.sra(a0, a0, 1);
                        R.addu(a0, a0, a1);
                        R.andi(a0, a0, 0xFF);
                        R.addu(a0, s3, a0);
                        R.andi(s3, a0, 0xFF);
                        PES6_BACK(0x0091DBA0u, 0x0091D36Cu, Verdict::Stop);
                    }
                }
                // 0x91D36C: the role's gate group
                R.lbu(a2, R.u32(s2) + kRole);
                R.sltiu(at, a2, 0x18);
                if (R(at) == 0u)
                    return Verdict::Skip;
                R.lui(a1, 0x93);
                R.sll(a0, a2, 2);
                R.addiu(a1, a1, -0x19F0);
                R.addu(a0, a0, a1);
                R.lw(a0, R.u32(a0));
                switch (R.u32(a0))
                {
                case kGroupForward: return groupForward();
                case kGroupDefender: return groupDefender();
                case kGroupMidfield: return groupMidfield();
                case kGroupSweeper: return groupSweeper();
                case kGroupFullBack: return groupFullBack();
                case kGroupStopper: return groupStopper();
                default: return Verdict::Skip; // 0x91DACC
                }
            }

            // forwards and attacking midfielders (roles 15..23): the +0x82 ability [?] (+10 when he is the line-up's marked
            // slot, at most 99) becomes a score s0; then attack rating +0x81 / 2 + s0 / 3 must reach a dice 0..49
            Verdict groupForward()
            {
                R.li(v0, 0x8B);
                R.lbu(a0, R.u32(s2) + kSlot);
                R.mult(v1, s0, v0);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, 0x1A90);
                R.addu(v0, v0, v1);
                R.lbu(v0, R.u32(v0) + 6u);
                if (R(a0) != R(v0))
                    R.u64(s7, 0);
                else
                    R.dli(s7, 0xA);
                if (!ability82(s0, 0x0091D40Cu))
                    return Verdict::Stop;
                R.addu(v0, s7, v0);
                R.slti(at, v0, 0x64);
                if (R(at) != 0u)
                {
                    R.lbu(a1, R.u32(s2) + kTeam);
                    R.li(v1, 0x8B);
                    R.lui(v0, 0x59);
                    R.lbu(a0, R.u32(s2) + kSlot);
                    R.addiu(v0, v0, 0x1A90);
                    R.mult(v1, a1, v1);
                    R.addu(v0, v0, v1);
                    R.lbu(v0, R.u32(v0) + 6u);
                    if (R(a0) != R(v0))
                        R.u64(s0, 0);
                    else
                        R.dli(s0, 0xA);
                    if (!ability82(a1, 0x0091D4A4u))
                        return Verdict::Stop;
                    R.addu(s0, s0, v0);
                }
                else
                    R.dli(s0, 0x63);
                R.li(a0, 0x32);
                PES6_CALL(fnRandom, 0x0091D4B0u, Verdict::Stop);
                R.move(s7, v0);
                if (!ability(s2, kAbility81, 0x28, 0x0091D504u))
                    return Verdict::Stop;
                R.sra(a1, v0, 1);
                if (R.s64(v0) < 0)
                {
                    R.addiu(v1, v0, 1);
                    R.sra(a1, v1, 1);
                }
                R.lui(v1, 0x5555);
                R.ori(v1, v1, 0x5556);
                R.mult(zero, v1, s0);
                R.srl(a0, s0, 31);
                R.mfhi(v1);
                R.addu(v1, v1, a0);
                R.addu(v1, a1, v1);
                R.slt(at, v1, s7);
                return R(at) == 0u ? Verdict::Roll : Verdict::Skip;
            }

            // defenders (roles 1, 2, 3, 6, 7): only at level 4: the attack rating against 50 + a dice 0..99, then the
            // attacker class 0x90B8B0 must be 2 or more
            Verdict groupDefender()
            {
                R.li(a0, 4);
                if (R(v1) == R(a0))
                {
                    R.li(a0, 100);
                    PES6_CALL(fnRandom, 0x0091D590u, Verdict::Stop);
                    R.sll(v1, s0, 4);
                    R.lbu(a2, R.u32(s2) + kSlot);
                    R.subu(a0, v1, s0);
                    R.addiu(s7, v0, 0x32);
                    if (!abilityOfTeam81Rest(0x0091D5E0u))
                        return Verdict::Stop;
                    R.slt(at, v0, s7);
                    if (R(at) != 0u)
                        return Verdict::Skip;
                    R.move(a0, s2);
                }
                else
                {
                    R.li(a0, 3);
                    if (R(v1) == R(a0))
                        return Verdict::Skip;
                    R.li(a0, 2);
                    if (R(v1) == R(a0))
                        return Verdict::Skip;
                    R.li(a0, 1);
                    if (R(v1) == R(a0))
                        return Verdict::Skip;
                    if (R(v1) == 0u)
                        return Verdict::Skip;
                    R.move(a0, s2);
                }
                R.u64(a1, 0);
                PES6_CALL(fnAttackerClass, 0x0091D5F8u, Verdict::Stop);
                R.andi(v1, v0, 0xFF);
                R.slti(at, v1, 2);
                return R(at) == 0u ? Verdict::Roll : Verdict::Skip;
            }
            // the squad read of the slot in a2 for the team whose (team * 15) is in a0, after the caller did the first
            // three instructions (v1 = team << 4, a2 = slot, a0 = v1 - team) and the dice's value (the original
            // interleaves them): +0x81 rescaled above 40
            bool abilityOfTeam81Rest(uint32_t site)
            {
                R.sll(v1, a0, 3);
                R.lui(v0, 0x59);
                R.subu(v1, v1, a0);
                R.addiu(v0, v0, 0x2980);
                R.sll(v1, v1, 8);
                R.li(a1, 0x28);
                R.addu(v0, v0, v1);
                R.sll(v1, a2, 4);
                R.subu(a0, v1, a2);
                R.sll(v1, a0, 3);
                R.subu(v1, v1, a0);
                R.sll(v1, v1, 3);
                R.addu(v0, v1, v0);
                R.lbu(v0, R.u32(v0) + kAbility81);
                R.andi(a0, v0, 0x7F);
                PES6_CALL(fnRescale, site, false);
                return true;
            }

            // midfielders (roles 10..14): the carrier must not be in a midfield role; the play midpoint in the attacking
            // half adds level / 2 to the urgency; then by level: 4 and 3 draw dice on the attack rating, others skip
            Verdict groupMidfield()
            {
                R.slti(at, v1, 4);
                if (R(at) != 0u)
                {
                    R.lui(v1, 0x59);
                    R.lbu(v1, R.u32(v1) + 0x1E4Cu);
                    if (R(v1) != 0u)
                    {
                        R.andi(a0, v1, 0xFF);
                        R.li(v1, 0xFF);
                        if (R(a0) == R(v1))
                            R.li(a1, 1);
                        else
                        {
                            R.li(v1, 0x17);
                            R.modulo(a1, a0, v1);
                        }
                        R.sll(v1, a1, 3);
                        R.lui(a0, 0x59);
                        R.addu(a1, v1, a1);
                        R.addiu(a0, a0, -0x1A50);
                        R.sll(a1, a1, 6);
                        R.li(v1, 0xD);
                        R.addu(s4, a0, a1); // (the carrier replaces the first man in s4 for the rest of the loop)
                        R.lbu(a0, R.u32(s4) + kRole);
                        static constexpr int32_t kMidRoles[5] = {0xD, 0xB, 0xE, 0xA, 0xC};
                        for (int i = 0; i < 5; ++i)
                        {
                            if (i != 0)
                                R.li(v1, kMidRoles[i]);
                            if (R(a0) == R(v1))
                                return Verdict::Skip;
                        }
                    }
                }
                R.move(a0, s2);
                PES6_CALL(fnMidpointAttacking, 0x0091D6B4u, Verdict::Stop);
                if (R(v0) != 0u)
                {
                    R.lbu(a0, R.u32(s2) + kTeam);
                    R.lui(v1, 0x59);
                    R.addiu(v1, v1, 0x1E00);
                    R.addu(v1, v1, a0);
                    R.lbu(v1, R.u32(v1) + 0xEEu);
                    R.srl(v1, v1, 1);
                    R.andi(v1, v1, 0xFF);
                    R.addu(v1, s3, v1);
                    R.andi(s3, v1, 0xFF);
                }
                // 0x91DBA8: by the team's level
                R.lbu(s0, R.u32(s2) + kTeam);
                R.lui(a0, 0x59);
                R.addiu(a0, a0, 0x1E00);
                R.li(v1, 4);
                R.addu(a0, a0, s0);
                R.lbu(a0, R.u32(a0) + 0xEEu);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0x0091DBC0u, 0x0091D760u, Verdict::Stop);
                    return midfieldFromSecondDice();
                }
                R.li(v1, 3);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0x0091DBCCu, 0x0091D6ECu, Verdict::Stop);
                    return midfieldFromFirstDice();
                }
                R.li(v1, 2);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0x0091DBD8u, 0x0091DACCu, Verdict::Stop);
                    return Verdict::Skip;
                }
                R.li(v1, 1);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0x0091DBE4u, 0x0091DACCu, Verdict::Stop);
                    return Verdict::Skip;
                }
                if (R(a0) == 0u)
                {
                    PES6_BACK(0x0091DBECu, 0x0091DACCu, Verdict::Stop);
                    return Verdict::Skip;
                }
                R.move(a0, s2);
                PES6_BACK(0x0091DBF4u, 0x0091D7DCu, Verdict::Stop);
                return midfieldClass();
            }
            // level 3 (0x91D6EC): the attack rating / 2 must reach 20 + a dice 0..99, then as level 4
            Verdict midfieldFromFirstDice()
            {
                R.li(a0, 100);
                PES6_CALL(fnRandom, 0x0091D6ECu, Verdict::Stop);
                R.sll(v1, s0, 4);
                R.lbu(a2, R.u32(s2) + kSlot);
                R.subu(a0, v1, s0);
                R.addiu(s7, v0, 0x14);
                if (!abilityOfTeam81Rest(0x0091D73Cu))
                    return Verdict::Stop;
                halfOfV0(v1);
                R.slt(at, v1, s7);
                if (R(at) != 0u)
                    return Verdict::Skip;
                return midfieldFromSecondDice();
            }
            // level 4 (0x91D760): the attack rating / 2 must reach 10 + a dice 0..99
            Verdict midfieldFromSecondDice()
            {
                R.li(a0, 100);
                PES6_CALL(fnRandom, 0x0091D760u, Verdict::Stop);
                R.lbu(a2, R.u32(s2) + kTeam);
                R.addiu(s0, v0, 0xA);
                if (!ability(s2, kAbility81, 0x28, 0x0091D7B4u))
                    return Verdict::Stop;
                halfOfV0(v1);
                R.slt(at, v1, s0);
                if (R(at) != 0u)
                    return Verdict::Skip;
                R.move(a0, s2);
                return midfieldClass();
            }
            // 0x91D7DC: the attacker class 0x90B8B0 must be 2 or more, then the sweeper's tail
            Verdict midfieldClass()
            {
                R.u64(a1, 0);
                PES6_CALL(fnAttackerClass, 0x0091D7DCu, Verdict::Stop);
                R.andi(v1, v0, 0xFF);
                R.slti(at, v1, 2);
                if (R(at) != 0u)
                    return Verdict::Skip;
                return groupSweeper();
            }

            // sweeper (role 5) and the tail of the midfield: level / 2 added to the urgency, then a 1 in 5 dice
            Verdict groupSweeper()
            {
                R.lbu(v1, R.u32(s2) + kTeam);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, 0x1E00);
                R.li(a0, 5);
                R.addu(v0, v0, v1);
                R.lbu(v0, R.u32(v0) + 0xEEu);
                R.srl(v0, v0, 1);
                R.andi(v0, v0, 0xFF);
                R.addu(v0, s3, v0);
                R.andi(s3, v0, 0xFF);
                PES6_CALL(fnRandom, 0x0091D818u, Verdict::Stop);
                return R(v0) == 0u ? Verdict::Roll : Verdict::Skip;
            }

            // full-backs (roles 8, 9): level 2 or more; with a partner on the other flank (0x914890) the level below 4
            // and his team class not 2 and 0x904AF0 on the partner veto; then a 1 in 10 dice
            Verdict groupFullBack()
            {
                R.slti(at, v1, 2);
                if (R(at) != 0u)
                    return Verdict::Skip;
                R.li(a1, 9);
                if (R(a2) != R(a1))
                {
                    R.lbu(a0, R.u32(s2) + kId);
                    PES6_CALL(fnPartner, 0x0091D85Cu, Verdict::Stop);
                    R.lbu(v1, R.u32(s2) + kTeam);
                }
                else
                {
                    R.lbu(a0, R.u32(s2) + kId);
                    R.li(a1, 8);
                    PES6_CALL(fnPartner, 0x0091D84Cu, Verdict::Stop);
                    R.lbu(v1, R.u32(s2) + kTeam);
                }
                R.andi(s0, v0, 0xFF);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, 0x1E00);
                R.addu(v0, v0, v1);
                R.lbu(v0, R.u32(v0) + 0xEEu);
                R.slti(at, v0, 4);
                if (R(at) != 0u)
                {
                    R.move(a0, s2);
                    PES6_CALL(fnTeamClass, 0x0091D888u, Verdict::Stop);
                    R.andi(v1, v0, 0xFF);
                    R.li(v0, 2);
                    const bool vetoed = R(v1) == R(v0);
                    if (!vetoed && R(s0) != 0u)
                    {
                        R.andi(v1, s0, 0xFF);
                        R.li(v0, 0xFF);
                        if (R(v1) == R(v0))
                            R.li(a0, 1);
                        else
                        {
                            R.li(v0, 0x17);
                            R.modulo(a0, v1, v0);
                        }
                        R.sll(v1, a0, 3);
                        R.lui(v0, 0x59);
                        R.addu(v1, v1, a0);
                        R.addiu(v0, v0, -0x1A50);
                        R.sll(v1, v1, 6);
                        R.addu(a0, v0, v1);
                        PES6_CALL(fnOnARun, 0x0091D8E4u, Verdict::Stop);
                        if (R(v0) != 0u)
                            return Verdict::Skip;
                    }
                }
                R.li(a0, 10);
                PES6_CALL(fnRandom, 0x0091D8F4u, Verdict::Stop);
                return R(v0) == 0u ? Verdict::Roll : Verdict::Skip;
            }

            // stopper (role 4): the attacker class 2 or more, level / 2 added to the urgency, then a 1 in 20 dice
            Verdict groupStopper()
            {
                R.move(a0, s2);
                R.u64(a1, 0);
                PES6_CALL(fnAttackerClass, 0x0091D910u, Verdict::Stop);
                R.andi(v1, v0, 0xFF);
                R.slti(v1, v1, 2);
                if (R(v1) != 0u)
                    return Verdict::Skip;
                R.lbu(v1, R.u32(s2) + kTeam);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, 0x1E00);
                R.li(a0, 0x14);
                R.addu(v0, v0, v1);
                R.lbu(v0, R.u32(v0) + 0xEEu);
                R.srl(v0, v0, 1);
                R.andi(v0, v0, 0xFF);
                R.addu(v0, s3, v0);
                R.andi(s3, v0, 0xFF);
                PES6_CALL(fnRandom, 0x0091D94Cu, Verdict::Stop);
                return R(v0) != 0u ? Verdict::Skip : Verdict::Roll;
            }

            // ---- the final dice (0x91D95C): finishing +0x6A / 10 + attack +0x81 / 20 + the urgency pick a roll 1 in
            // 10 / 8 / 4 (8 or more: no roll); passing it makes him the runner
            Flow finalRoll()
            {
                if (!ability(s2, kAbility6A, 0x14, 0x0091D9A4u))
                    return Flow::Stop;
                R.lui(v1, 0x6666);
                R.ori(v1, v1, 0x6667);
                R.mult(zero, v1, v0);
                R.srl(a3, v0, 31);
                R.mfhi(v0);
                R.sra(v0, v0, 2);
                R.addu(s0, v0, a3);
                if (!ability(s2, kAbility81, 0x28, 0x0091DA14u))
                    return Flow::Stop;
                R.lui(v1, 0x6666);
                R.ori(v1, v1, 0x6667);
                R.mult(zero, v1, v0);
                R.srl(a1, v0, 31);
                R.mfhi(a0);
                R.andi(v1, s3, 0xFF);
                R.sra(a0, a0, 3);
                R.addu(a0, a0, a1);
                R.addu(a0, s0, a0);
                R.addu(v1, v1, a0);
                R.sltiu(at, v1, 8);
                if (R(at) != 0u)
                {
                    R.lui(a0, 0x93);
                    R.sll(v1, v1, 2);
                    R.addiu(a0, a0, -0x1A10);
                    R.addu(v1, v1, a0);
                    R.lw(v1, R.u32(v1));
                    switch (R.u32(v1))
                    {
                    case kRoll10:
                        R.li(a0, 10);
                        PES6_CALL(fnRandom, 0x0091DA70u, Flow::Stop);
                        if (R(v0) != 0u)
                            return Flow::Go;
                        break;
                    case kRoll8:
                        R.li(a0, 8);
                        PES6_CALL(fnRandom, 0x0091DA88u, Flow::Stop);
                        if (R(v0) != 0u)
                            return Flow::Go;
                        break;
                    default: // kRoll4
                        R.li(a0, 4);
                        PES6_CALL(fnRandom, 0x0091DAA0u, Flow::Stop);
                        if (R(v0) != 0u)
                            return Flow::Go;
                        break;
                    }
                }
                setRunner(s2);
                return Flow::Done;
            }

            // ---- the epilogue (0x91DBFC)
            Result finish()
            {
                R.u64(ra, g.read<uint64_t>(sp + 0x80));
                SET_GPR_VEC(c, s7, g.read<__m128i>(sp + 0x70));
                SET_GPR_VEC(c, s6, g.read<__m128i>(sp + 0x60));
                SET_GPR_VEC(c, s5, g.read<__m128i>(sp + 0x50));
                SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 0x40));
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 0x30));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 0x20));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 0x10));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0x00));
                R.s32(spr, sp + kFrame);
                c->branch_pc = 0x0091DC20u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // the jump tables must hold only the targets the recompiled code knows (else the original runs, untouched)
        bool tablesKnown(Guest &g)
        {
            auto in = [&](uint32_t table, uint32_t n, std::initializer_list<uint32_t> ok) {
                for (uint32_t i = 0; i < n; ++i)
                {
                    const uint32_t t = g.read<uint32_t>(table + 4u * i);
                    bool found = false;
                    for (uint32_t k : ok)
                        found = found || k == t;
                    if (!found)
                        return false;
                }
                return true;
            };
            return in(kJumpCarrier, 15, {kCarrierRun, kSkipCarrier}) &&
                   in(kJumpArrow, 6, {kFlipsThree, kFlipsTwo, kFlipsOne, kSkipCarrier}) &&
                   in(kJumpRole, 24, {kGroupForward, kGroupDefender, kGroupMidfield, kGroupSweeper, kGroupFullBack,
                                      kGroupStopper, kGroupSkip}) &&
                   in(kJumpDice, 8, {kRoll10, kRoll8, kRoll4});
        }

        Result forwardRunner(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - kFrame;
            if (!Guest::isPlainRam(sp, kFrame) || !tablesKnown(g))
                return Result::Declined;
            Cpu R{g, c};
            Fwd F{g, c, R, sp};
            // the prologue: a frame of 0x90, ra and s0..s7 saved (quadwords)
            R.s32(spr, sp);
            R.lui(v1, 0x59);
            g.write64(sp + 0x80, g.reg64(ra));
            g.write128(sp + 0x70, g.reg128(s7));
            g.write128(sp + 0x60, g.reg128(s6));
            g.write128(sp + 0x50, g.reg128(s5));
            g.write128(sp + 0x40, g.reg128(s4));
            g.write128(sp + 0x30, g.reg128(s3));
            g.write128(sp + 0x20, g.reg128(s2));
            g.write128(sp + 0x10, g.reg128(s1));
            g.write128(sp + 0x00, g.reg128(s0));
            Flow f = F.gate();
            if (f == Flow::Go)
                f = F.firstMan();
            if (f == Flow::Go)
                f = F.currentRunner();
            if (f == Flow::Go)
                f = F.carrierRuns();
            if (f == Flow::Go)
                f = F.candidates();
            if (f == Flow::Stop)
                return Result::Resumed;
            return F.finish();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addForwardRunnerRewrites()
    {
        Rewrite r{"Pes6AiJob_ForwardRunner", "frx", 0x0091C9C0u, &forwardRunner, false, 4000000, 200000, 4096, 0, {}};
        r.image = "training_free";
        r.wholeRam = true;
        add(r);
    }
}
