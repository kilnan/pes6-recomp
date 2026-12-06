// The team AI's jobs (docs/GAME_AI.md §11.1), rewritten readable, group aiteam (part of the "Classic AI, deciphered"
// variant PES6_REWRITE=aiclassic), all in the training_free overlay:
//   0x918780  Pes6AiJob_OverlapRunner   (the overlap runner of the team with the ball: task byte 0xCB52AB, decision 28)
//   0x91A380  Pes6AiJob_OverlapEligible (whether one player may make that run)
//   0x918D80  Pes6AiJob_MainPresser     (the presser of the team without the ball: task byte 0xCB52AE, decision 51)
//
// How it is written: as ai_behaviours.cpp. The logic reads as the game does it; every call goes through the function
// table, every backward branch is a real checkpoint, the frame and the callee-saved registers are the original's at
// every call. Some callees are leaf functions (0x905170 is empty, 0xAFBAB0, 0x90B990, 0x904AF0), so every scratch
// register the original writes is mirrored ("footprint" lines, no game logic).
#include "ai_jobs.h"
#include "game_types.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        OverlapTuning g_overlap;
        PresserTuning g_presser;
    }
    OverlapTuning &overlapTuning() { return g_overlap; }
    PresserTuning &presserTuning() { return g_presser; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kRecords = 0x0058E5B0u, kRecordStride = 0x240u; // the match players, by id % 23
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kFirstMan = 0x00591E4Fu;     // u8[2][2]: per side the first man to the ball (+ 2 * side)
        constexpr uint32_t kFrontX = 0x00591E80u;       // float[2] by side: the side's most advanced outfielder's x
        constexpr uint32_t kLineX = 0x00591E90u;        // float[2] by side: the side's offside line (0x907230)
        constexpr uint32_t kKeeperHolds = 0x00591F14u;  // u8: the keeper holds the ball (not open play)
        constexpr uint32_t kThreatWarmup = 0x00CB52C8u; // u8: counts up in 0x911160 (the jobs' gate G)
        constexpr uint32_t kThreatWarmupMin = 0x005926ECu; // u8
        constexpr uint32_t kOverlapTask = 0x00CB52ABu;  // u8: the overlap runner's id (decision 28), 0 = none
        constexpr uint32_t kBallPtr = 0x003E7574u;      // *(gp - 32252): the ball object (+0x10 x, +0x18 z)
        constexpr uint32_t kRoleTable = 0x0092E4E0u;    // training_free data: 0x91A380's jump table, roles 29..40
        constexpr uint32_t kForwardCase = 0x0091A574u, kCommonCase = 0x0091A690u; // its two targets
        constexpr uint8_t kOverlapDecision = 28u, kSupportDecision = 22u;
        // the player record's fields
        constexpr uint32_t kRole = 0x10u, kSlot = 0x11u, kTeam = 0x12u, kSide = 0x13u, kDir = 0x14u;
        constexpr uint32_t kX = 0xE0u, kZ = 0xE8u;
        constexpr uint32_t kKeenness = 0x1CAu; // u8: the player's attacking keenness (dice percent) [?]
        constexpr uint32_t kDecision = 0x1DDu;
        // the squad record's bytes
        constexpr uint32_t kSquadOverlapAbility = 0x6Au; // & 0x7F: how far from the ball the run is still made [?]
        constexpr uint32_t kSquadFlag7A = 0x7Au, kSquadFlag7C = 0x7Cu, kSquadFlag7D = 0x7Du, kSquadFlag7E = 0x7Eu,
                           kSquadFlag80 = 0x80u; // bit 7: the card skills [?]

        // the functions they call
        constexpr uint32_t fnInPlay = 0xA07B40u;        // the ball in play
        constexpr uint32_t fnFirstOutfield = 0x98EC40u;  // (0: the team with the ball, 1: without): its first outfield record
        constexpr uint32_t fnCountDecision = 0x9051D0u; // (side, d): how many of the side's 11 are in decision d
        constexpr uint32_t fnOverlapEligible = 0x91A380u; // (p): may p make the overlap run
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;       // (p): the player takes part
        constexpr uint32_t fnKeenDice = 0x9041F0u;      // (p): keenness +0x1CA >= 2 and a dice of +0x1CA + 20 %
        constexpr uint32_t fnAlwaysNo = 0x905170u;      // (p): empty in this build (returns 0)
        constexpr uint32_t fnTeamMateByRole = 0x914890u; // (id, role): the id of p's team-mate with that role, 0 = none
        constexpr uint32_t fnOnARun = 0x904AF0u;        // (record): his decision is one of the runs / set pieces
        constexpr uint32_t fnOwnKeeper = 0xAFBAB0u;     // (id): the first id of his team (1 or 12)
        constexpr uint32_t fnCountOrders = 0xC23970u;   // (p, 6): the order slots of type 6 on p (result unused)
        constexpr uint32_t fnDice = 0xBBB780u;          // (n): rand() % 100 < n
        constexpr uint32_t fnArrowClass = 0x90B990u;    // (p): +0x1DC 0/1/7 -> 0; 3/4/5 -> 2; else 1
        constexpr uint32_t fnRescale = 0x288670u;       // (v, base)
        constexpr uint32_t fnRunWouldEnd = 0x915660u;   // (p, d): decision d's end test (28: team lost the ball, ...)
        // MainPresser
        constexpr uint32_t kPressTask = 0x00CB52AEu;    // u8: the main presser's id (decision 51), 0 = none
        constexpr uint8_t kPressDecision = 51u;
        constexpr uint32_t kBreakState = 0x003E7A08u;   // *(gp - 31080): per side breakaway flags [0..1]
        constexpr uint32_t kRunnersClear = 0x00CB5308u; // u8: 0x905AE0's "fewer than 2 blockers" timer
        constexpr uint32_t kCarrierSpace = 0x00CB5397u; // u8: 0x905600, the carrier has room ahead
        constexpr uint32_t kAllCovered = 0x00CB53C5u;   // u8: 0x90D6F0, every dangerous attacker is marked
        constexpr uint32_t kBallOwner = 0x00591E4Cu;    // u8: the id on the ball, 0 = none
        constexpr uint32_t kPredictAhead = 0x005926E6u; // u8: which tick of the ball's predicted path
        constexpr uint32_t kBallPathZ = 0xB7Cu;         // the ball object's predicted z, float[] per tick
        constexpr uint32_t kHeading = 0x120u, kField124 = 0x124u, kBallTime = 0x110u; // record fields
        constexpr uint32_t fnBallInAttackZone = 0x98F4A0u; // (p): the ball (as p's team sees it) past +-3008 ahead
        constexpr uint32_t fnConeCount = 0x990590u;     // (p, heading, reach, +0x124, 1): players in the cone ahead [?]
        constexpr uint32_t fnPhaseOf = 0x98ED30u;       // (id): MatchPlayer::teamPhase
        constexpr uint32_t fnPressCandidate = 0x9192A0u; // (p): a centre-back (role < 8, class 7, not the first man,
                                                         // not marking a threat >= 2, not on a run, |dz| to the ball
                                                         // <= 8729, not in 45)

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20,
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
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
        };
        uint32_t bitsOf(float v)
        {
            uint32_t b;
            std::memcpy(&b, &v, 4);
            return b;
        }
        uint32_t squadOf(uint8_t team, uint8_t slot) { return kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride; }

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
        // 0x918780 Pes6AiJob_OverlapRunner (team job, list 2 phase DC; no arguments)
        //   With the gate G (open play: 0x591F14 = 0, the ball in play, 0xCB52C8 >= 0x5926EC) and nobody of the team
        //   with the ball already in decision 28: the 10 outfield players of the team with the ball are tested
        //   (0x91A380) and the LAST one who may goes into 0xCB52AB (0 = nobody); the player's dispatcher then turns
        //   his decision 8 into 28 (0x915EA0). G fails: 0xCB52AB cleared. Someone already running: unchanged.
        enum RunnerPath : int
        {
            R_KeeperHolds, R_NotInPlay, R_Warmup, R_AlreadyRunning, R_Scan, R_Found, R_NoneFound, R_Count
        };
        const char *const kRunnerNames[R_Count] = {"keeperHolds", "notInPlay", "warmup", "alreadyRunning", "scan",
                                                   "found", "noneFound"};
        uint64_t g_runnerHits[R_Count];
        const Coverage g_runnerCov{"0x918780 Pes6AiJob_OverlapRunner", kRunnerNames, g_runnerHits, R_Count};
        Result overlapRunner(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 64u;
            if (!Guest::isPlainRam(sp, 64u))
                return Result::Declined;
            auto hit = [](int path) { ++g_runnerHits[path]; };
            // footprint: the prologue (frame of 64: ra, s0-s2 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));

            // the epilogue (0x918860)
            auto finish = [&]() -> Result {
                R.u64(ra, g.read<uint64_t>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 64u);
                c->branch_pc = 0x00918870u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };

            // the gate G (the flag in v1, joined at 0x9187A8)
            const uint8_t keeperHolds = g.read<uint8_t>(kKeeperHolds);
            R.ze32(v1, keeperHolds);
            if (keeperHolds != 0u)
            {
                hit(R_KeeperHolds);
                R.u64(v1, 0);
            }
            else
            {
                PES6_CALL(fnInPlay, 0x9187C0u);
                if (R(v0) == 0u)
                {
                    hit(R_NotInPlay);
                    R.u64(v1, 0);
                    PES6_BACK(0x9187D0u, 0x9187A8u);
                }
                else
                {
                    const uint8_t warmup = g.read<uint8_t>(kThreatWarmup), warmupMin = g.read<uint8_t>(kThreatWarmupMin);
                    R.ze32(a0, warmup);
                    R.ze32(v1, warmupMin);
                    R.u64(at, warmup < warmupMin ? 1u : 0u);
                    if (warmup >= warmupMin)
                    {
                        R.u64(v1, 1u);
                        PES6_BACK(0x9187ECu, 0x9187A8u);
                    }
                    else
                    {
                        hit(R_Warmup);
                        R.u64(v1, 0);
                        PES6_BACK(0x9187F4u, 0x9187A8u);
                    }
                }
            }
            if (R(v1) == 0u) // G fails: nobody
            {
                R.s32(v1, 0x00CB0000u); // footprint
                g.write<uint8_t>(kOverlapTask, 0);
                return finish();
            }

            // somebody of the team with the ball already on the run: nothing changes
            R.u64(a0, 0);
            R.u64(s0, 0);
            PES6_CALL(fnFirstOutfield, 0x9187FCu);
            const uint32_t first = R.u32(v0);
            R.ze32(a0, g.read<uint8_t>(first + kSide));
            R.u64(s2, R(v0));
            R.s32(a1, kOverlapDecision);
            PES6_CALL(fnCountDecision, 0x91880Cu);
            if (R(v0) != 0u)
            {
                hit(R_AlreadyRunning);
                return finish();
            }

            // the 10 outfield players: the last who may run
            hit(R_Scan);
            R.u64(s1, 0);
            for (;;)
            {
                R.u64(a0, R(s2));
                PES6_CALL(fnOverlapEligible, 0x918824u);
                R.u64(v1, R(v0) & 0xFFu);
                if (R(v1) != 0u)
                    R.ze32(s0, g.read<uint8_t>(R.u32(s2) + 0x00u));
                R.s32(v1, R.u32(s1) + 1u);
                R.u64(s1, R(v1) & 0xFFu);
                R.u64(v1, R(s1) < 10u ? 1u : 0u);
                R.s32(s2, R.u32(s2) + kRecordStride);
                if (R(v1) == 0u)
                    break;
                PES6_BACK(0x91884Cu, 0x918824u);
            }
            hit(R(s0) != 0u ? R_Found : R_NoneFound);
            R.s32(v1, 0x00CB0000u); // footprint
            g.write<uint8_t>(kOverlapTask, uint8_t(R(s0)));
            PES6_BACK(0x918858u, 0x91881Cu);
            return finish();
        }

        // =============================================================================================================
        // 0x91A380 Pes6AiJob_OverlapEligible (a0 = the player of the team with the ball) -> v0 = 1: he may make the
        //   overlap run (decision 28). All of:
        //   1. he takes part (0xBDB8B0) and is not his side's first man to the ball;
        //   2. his keenness dice (0x9041F0: +0x1CA >= 2 and rand % 100 < +0x1CA + 20); 0x905170 (empty, never vetoes);
        //   3. a full-back (role 8 or 9) only while his partner on the other flank (role 9 or 8, 0x914890) is not
        //      himself on a run or at a set piece (0x904AF0);
        //   4. counted over his 10 outfield team-mates: those coming short (decision 22) and those already
        //      overlapping (decision 28);
        //   5. the forwards of the roles the jump table sends to 0x91A574 (29-31, 33, 35, 36, 38, 40 in this build):
        //      when not beyond the opponents' offside line, a dice of +0x1CA / 2 (+30 with flag +0x7A, else +10 with
        //      +0x80 or +0x7E) is rolled and ignored, and with anybody coming short or overlapping the test stops
        //      here (no);
        //   6. the chance: +0x1CA / 5 (+30 with flag +0x7C, else +15 with +0x7D) when his x is 1536..4096 from his
        //      side's most advanced outfielder (0x591E80), else 0; +15 for roles 31-35; the dice only when his
        //      "arrow" class is not 3/4/5 (0x90B990 < 2);
        //   7. the ball no farther along x than 6732.5 + 32 x squad +0x6A (rescaled above 20);
        //   8. decision 28's end test (0x915660: e.g. his team lost the ball) does not fire;
        //   9. nobody already overlapping, he has the squad flag +0x7C or +0x7D, and he is not already in 22 or 28.
        enum EligiblePath : int
        {
            E_NotOnPitch, E_FirstMan, E_KeenDice, E_AlwaysNo, E_FullBack, E_PartnerBusy, E_ForwardCase,
            E_ForwardBeyondLine, E_ForwardFlag7A, E_ForwardFlag80, E_ForwardFlag7E, E_ForwardDiceWin, E_ForwardNearZ,
            E_ForwardBusy, E_FrontNear, E_FrontFar, E_FrontRange, E_Flag7C, E_Flag7D, E_MidRole, E_ArrowBlocked,
            E_DiceWin, E_BallFar, E_RunWouldEnd, E_NotChosen, E_TeamMateOverlapping, E_NoFlag, E_AlreadyRunning,
            E_Eligible, E_Count
        };
        const char *const kEligibleNames[E_Count] = {
            "notOnPitch", "firstMan", "keenDice", "alwaysNo", "fullBack", "partnerBusy", "forwardCase",
            "forwardBeyondLine", "forwardFlag7A", "forwardFlag80", "forwardFlag7E", "forwardDiceWin", "forwardNearZ",
            "forwardBusy", "frontNear", "frontFar", "frontRange", "flag7C", "flag7D", "midRole", "arrowBlocked",
            "diceWin", "ballFar", "runWouldEnd", "notChosen", "teamMateOverlapping", "noFlag", "alreadyRunning",
            "eligible"};
        uint64_t g_eligibleHits[E_Count];
        const Coverage g_eligibleCov{"0x91A380 Pes6AiJob_OverlapEligible", kEligibleNames, g_eligibleHits, E_Count};
        Result overlapEligible(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::OverlapTuning &T = ai::overlapTuning();
            const uint32_t sp = g.sp() - 112u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 112u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            for (uint32_t i = 0; i < 12u; ++i) // (a role target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kRoleTable + 4u * i);
                if (label != kForwardCase && label != kCommonCase)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_eligibleHits[path]; };
            // footprint: the prologue (frame of 112: ra, s0-s4 as quadwords, f20)
            R.s32(spr, sp);
            g.write64(sp + 96, g.reg64(ra));
            g.write128(sp + 80, g.reg128(s4));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            R.u64(s3, R(a0));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 0, c->f[20]);

            // the epilogue (0x91A944), v0 set
            auto finish = [&]() -> Result {
                R.u64(ra, g.read<uint64_t>(sp + 96));
                c->f[20] = g.read<float>(sp + 0);
                SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + 112u);
                c->branch_pc = 0x0091A960u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto no = [&](int path) -> Result {
                hit(path);
                R.u64(v0, 0);
                return finish();
            };
            // the squad record as the original addresses it: the registers it leaves (variant A: a2 = team * 105,
            // a1 = the squads, a0 = the record; variant B: a1 = team * 105, a0 = the squads, v1 = the record)
            auto squadA = [&]() -> uint32_t {
                const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
                R.s32(a2, team * 105u);
                R.s32(a1, kSquads);
                R.s32(a0, squadOf(team, slot));
                return squadOf(team, slot);
            };
            auto squadB = [&]() -> uint32_t {
                const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
                R.s32(a1, team * 105u);
                R.s32(a0, kSquads);
                R.s32(v1, squadOf(team, slot));
                return squadOf(team, slot);
            };
            auto flag = [&](uint32_t squad, uint32_t off) -> uint32_t { return g.read<uint8_t>(squad + off) >> 7; };

            // 1. he takes part and is not the first man to the ball
            PES6_CALL(fnOnPitch, 0x91A3A0u);
            if (R(v0) == 0u)
                return no(E_NotOnPitch);
            {
                const uint8_t side = g.read<uint8_t>(p + kSide), id = g.read<uint8_t>(p + 0x00u);
                const uint8_t firstMan = g.read<uint8_t>(kFirstMan + 2u * side);
                R.s32(v1, 2u * side); // footprint
                R.ze32(a0, id);
                R.ze32(v0, firstMan);
                if (id == firstMan)
                    return no(E_FirstMan);
            }
            // 2. his keenness dice
            R.u64(a0, R(s3));
            PES6_CALL(fnKeenDice, 0x91A3DCu);
            R.u64(v0, R(v0) & 0xFFu);
            if (R(v0) == 0u)
                return no(E_KeenDice);
            R.u64(a0, R(s3));
            PES6_CALL(fnAlwaysNo, 0x91A3F8u);
            if (R(v0) != 0u)
                return no(E_AlwaysNo);
            // 3. a full-back: his partner on the other flank must not be on a run
            {
                const uint8_t role = g.read<uint8_t>(p + kRole);
                R.ze32(v1, role);
                R.s32(a1, 9u);
                if (role == 9u || role == 8u)
                {
                    hit(E_FullBack);
                    R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                    if (role == 9u)
                    {
                        R.s32(a1, 8u);
                        PES6_CALL(fnTeamMateByRole, 0x91A43Cu);
                    }
                    else
                    {
                        R.s32(v0, 8u);
                        PES6_CALL(fnTeamMateByRole, 0x91A42Cu);
                    }
                    R.u64(v1, R(v0) & 0xFFu);
                }
                else
                {
                    R.s32(v0, 8u); // footprint
                    R.u64(v1, 0);
                }
                const uint32_t partner = R.u32(v1);
                if (partner != 0u)
                {
                    R.s32(v0, 255u);
                    uint32_t idx = 1u;
                    if (partner != 255u)
                    {
                        R.s32(v0, 23u);
                        c->lo = uint64_t(int64_t(int32_t(partner) / 23));
                        c->hi = uint64_t(int64_t(int32_t(partner) % 23));
                        R.u64(a0, c->hi);
                        idx = R.u32(a0);
                    }
                    else
                        R.s32(a0, 1u);
                    R.s32(v1, idx * 576u); // footprint
                    R.s32(v0, kRecords);
                    R.s32(a0, kRecords + idx * kRecordStride);
                    PES6_CALL(fnOnARun, 0x91A47Cu);
                    if (R(v0) != 0u)
                        return no(E_PartnerBusy);
                }
            }
            // 4. his team-mates coming short (22) and overlapping (28)
            R.ze32(a0, g.read<uint8_t>(p + 0x00u));
            R.u64(s1, 0);
            R.u64(s0, 0);
            PES6_CALL(fnOwnKeeper, 0x91A49Cu);
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v0, 255u);
            R.s32(v1, R.u32(v1) + 1u);
            if (R(v1) == R(v0)) // (never: the keeper is 1 or 12)
                R.s32(a0, 1u);
            else
            {
                R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                PES6_CALL(fnOwnKeeper, 0x91A4B8u);
                R.u64(v0, R(v0) & 0xFFu);
                R.s32(a0, R.u32(v0) + 1u);
            }
            {
                const uint32_t firstOutfield = R.u32(a0);
                R.s32(v1, firstOutfield * 576u); // footprint
                R.s32(v0, kRecords);
                R.u64(a0, R(s3));
                R.s32(a1, 6u);
                R.s32(s2, kRecords + firstOutfield * kRecordStride);
            }
            PES6_CALL(fnCountOrders, 0x91A4E4u);
            R.u64(s4, 0);
            for (;;)
            {
                R.u64(a0, R(s2));
                PES6_CALL(fnOnPitch, 0x91A4F0u);
                if (R(v0) != 0u)
                {
                    const uint8_t d = g.read<uint8_t>(R.u32(s2) + kDecision);
                    R.ze32(v1, d);
                    R.s32(v0, kSupportDecision);
                    if (d == kSupportDecision)
                        R.s32(s1, R.u32(s1) + 1u);
                    R.s32(v0, kOverlapDecision);
                    if (d == kOverlapDecision)
                        R.s32(s0, R.u32(s0) + 1u);
                }
                R.s32(s4, R.u32(s4) + 1u);
                R.u64(v0, int64_t(R(s4)) < 10 ? 1u : 0u);
                R.s32(s2, R.u32(s2) + kRecordStride);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x91A530u, 0x91A4F0u);
            }
            const uint32_t shortCount = R.u32(s1), overlapCount = R.u32(s0);

            // 5. the forwards' case (the jump table by role 29..40)
            const int32_t dirS = g.read<int16_t>(p + kDir);
            const uint8_t role = g.read<uint8_t>(p + kRole);
            R.s32(v1, uint32_t(dirS));
            R.u64(s2, 0);
            R.fbits(0, uint32_t(dirS));
            R.s32(v0, uint32_t(role) - 29u);
            R.u64(at, R(v0) < 12u ? 1u : 0u);
            const float dir = FPU_CVT_S_W(dirS);
            c->f[2] = dir;
            uint32_t label = kCommonCase;
            if (R(at) != 0u)
            {
                R.s32(v1, kRoleTable); // footprint
                label = g.read<uint32_t>(kRoleTable + 4u * (role - 29u));
                R.s32(v0, label);
            }
            if (label == kForwardCase)
            {
                hit(E_ForwardCase);
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const float x = g.read<float>(p + kX);
                const uint32_t lineAddr = kLineX + 4u * (side ^ 1u);
                const float line = g.read<float>(lineAddr);
                R.s32(v1, (side ^ 1u) << 2); // footprint
                R.s32(v0, lineAddr);
                c->f[0] = FPU_MUL_S(x, c->f[2]);
                c->f[1] = FPU_MUL_S(line, c->f[2]);
                const bool beyond = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(beyond);
                if (beyond)
                    hit(E_ForwardBeyondLine);
                else
                {
                    // a dice rolled and ignored (and a distance to the ball computed and ignored)
                    uint32_t chance = uint32_t(g.read<uint8_t>(p + kKeenness)) >> 1;
                    const uint32_t squad = squadA();
                    uint32_t b = flag(squad, kSquadFlag7A);
                    R.u64(v1, b);
                    R.s32(v0, chance);
                    int bonus = 0; // 0 none, 1 +30 (7A), 2 +10 (80 or 7E)
                    if (b != 0u)
                    {
                        hit(E_ForwardFlag7A);
                        bonus = 1;
                    }
                    else
                    {
                        b = flag(squad, kSquadFlag80);
                        R.u64(v1, b);
                        if (b != 0u)
                        {
                            hit(E_ForwardFlag80);
                            bonus = 2;
                        }
                        else
                        {
                            b = flag(squad, kSquadFlag7E);
                            R.u64(v1, b);
                            if (b != 0u)
                            {
                                hit(E_ForwardFlag7E);
                                bonus = 2;
                            }
                        }
                    }
                    if (bonus != 0)
                    {
                        chance += bonus == 1 ? 30u : 10u;
                        R.s32(v0, chance);
                        PES6_BACK(bonus == 1 ? 0x91A90Cu : 0x91A914u, 0x91A628u);
                    }
                    R.u64(a0, uint64_t(int64_t(int16_t(chance))));
                    PES6_CALL(fnDice, 0x91A62Cu);
                    if (R(v0) != 0u)
                    {
                        hit(E_ForwardDiceWin);
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        R.s32(v1, ball);
                        c->f[1] = g.read<float>(p + kZ);
                        c->f[0] = g.read<float>(ball + 0x18u);
                        c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        R.u64(v0, 0x45086400u);
                        R.fbits(0, 0x45086400u); // 2182.25
                        const bool nearZ = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(nearZ);
                        if (nearZ)
                        {
                            hit(E_ForwardNearZ);
                            c->f[0] = g.read<float>(ball + 0x10u);
                            c->f[1] = g.read<float>(p + kX);
                            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                            c->f[0] = FPU_ABS_S(c->f[0]);
                        }
                    }
                    if (shortCount != 0u || overlapCount != 0u)
                        R.s32(s2, 255u);
                }
            }
            R.s32(v0, 255u);
            if (R(s2) == 255u)
            {
                hit(E_ForwardBusy);
                R.u64(s2, 0);
            }
            else
            {
                // 6. the chance, by the distance to his side's most advanced outfielder
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint32_t frontAddr = kFrontX + 4u * side;
                const float x = g.read<float>(p + kX), front = g.read<float>(frontAddr);
                R.s32(v1, uint32_t(side) << 2); // footprint
                c->f[0] = x;
                c->f[1] = FPU_SUB_S(x, front);
                c->f[2] = FPU_ABS_S(c->f[1]);
                R.s32(v0, bitsOf(T.frontNear));
                R.fbits(0, bitsOf(T.frontNear));
                bool inRange = false;
                const bool near = FPU_C_OLT_S(c->f[2], c->f[0]);
                R.fcc(near);
                if (near)
                    hit(E_FrontNear);
                else
                {
                    c->f[1] = FPU_ABS_S(c->f[1]);
                    R.s32(v0, bitsOf(T.frontFar));
                    R.fbits(0, bitsOf(T.frontFar));
                    inRange = FPU_C_OLE_S(c->f[1], c->f[0]);
                    R.fcc(inRange);
                    if (!inRange)
                        hit(E_FrontFar);
                }
                if (inRange)
                {
                    hit(E_FrontRange);
                    const uint32_t keen = g.read<uint8_t>(p + kKeenness);
                    R.ze32(v1, keen);
                    R.u64(v0, 0x66666667u); // footprint: the division by 5 as a multiplication
                    const int64_t prod = int64_t(int32_t(0x66666667u)) * int64_t(int32_t(keen));
                    c->lo = uint64_t(int64_t(int32_t(prod)));
                    c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
                    R.s32(a2, keen >> 31);
                    R.s32(v0, uint32_t(int32_t(c->hi) >> 1));
                    uint32_t chance = uint32_t(int32_t(keen) / T.keenDiv);
                    const uint32_t squad = squadB();
                    uint32_t b = flag(squad, kSquadFlag7C);
                    R.u64(v0, b);
                    if (b != 0u)
                    {
                        hit(E_Flag7C);
                        chance += uint32_t(T.flag7CBonus);
                    }
                    else
                    {
                        b = flag(squad, kSquadFlag7D);
                        R.u64(v0, b);
                        if (b != 0u)
                        {
                            hit(E_Flag7D);
                            chance += uint32_t(T.flag7DBonus);
                        }
                    }
                    R.s32(s1, chance);
                }
                else
                    R.u64(s1, 0);
                const uint8_t role2 = g.read<uint8_t>(p + kRole);
                R.ze32(v1, role2);
                R.u64(v0, role2 < T.midRoleLo ? 1u : 0u);
                if (role2 >= T.midRoleLo)
                {
                    R.u64(at, role2 < T.midRoleHi + 1u ? 1u : 0u);
                    if (role2 <= T.midRoleHi)
                    {
                        hit(E_MidRole);
                        R.s32(s1, R.u32(s1) + uint32_t(T.midRoleBonus));
                    }
                }
                R.u64(a0, R(s3));
                PES6_CALL(fnArrowClass, 0x91A7B0u);
                R.u64(v0, R(v0) & 0xFFu);
                R.u64(at, R(v0) < 2u ? 1u : 0u);
                if (R(at) == 0u)
                    hit(E_ArrowBlocked);
                else
                {
                    R.u64(a0, uint64_t(int64_t(int16_t(R.u32(s1)))));
                    PES6_CALL(fnDice, 0x91A7CCu);
                    if (R(v0) != 0u)
                    {
                        hit(E_DiceWin);
                        R.s32(s2, 1u);
                    }
                }
            }

            // 7. the ball not too far along x (f20 = the distance, saved by the callees)
            {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(v0, ball);
                c->f[1] = g.read<float>(p + kX);
                c->f[0] = g.read<float>(ball + 0x10u);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[20] = FPU_ABS_S(c->f[0]);
                const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
                const uint8_t ability = g.read<uint8_t>(squadOf(team, slot) + kSquadOverlapAbility);
                R.s32(a2, team * 105u); // footprint
                R.s32(a0, kSquads);
                R.s32(v1, kSquads + team * kSquadTeamStride);
                R.s32(a1, uint32_t(T.abilityBase));
                R.ze32(v0, ability);
                R.u64(a0, ability & 0x7Fu);
                PES6_CALL(fnRescale, 0x91A83Cu);
                const uint32_t scaled = R.u32(v0) * uint32_t(T.ballRangeAbility);
                R.s32(v1, scaled);
                R.fbits(1, scaled);
                R.u64(v0, bitsOf(T.ballRange));
                c->f[1] = FPU_CVT_S_W(int32_t(scaled));
                R.fbits(0, bitsOf(T.ballRange));
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                const bool inReach = FPU_C_OLE_S(c->f[20], c->f[0]);
                R.fcc(inReach);
                if (!inReach)
                {
                    hit(E_BallFar);
                    R.u64(s2, 0);
                }
            }
            // 8. decision 28's end test
            R.u64(a0, R(s3));
            R.s32(a1, kOverlapDecision);
            PES6_CALL(fnRunWouldEnd, 0x91A878u);
            if (R(v0) != 0u)
            {
                hit(E_RunWouldEnd);
                R.u64(s2, 0);
            }
            // 9. nobody overlapping yet, his card flags, not already running
            if (R(s2) == 0u)
                return no(E_NotChosen);
            if (R(s0) != 0u)
                return no(E_TeamMateOverlapping);
            {
                const uint32_t squad = squadB();
                uint32_t b = flag(squad, kSquadFlag7C);
                R.u64(v0, b);
                if (b == 0u)
                {
                    b = flag(squad, kSquadFlag7D);
                    R.u64(v0, b);
                    if (b == 0u)
                        return no(E_NoFlag);
                }
            }
            {
                const uint8_t d = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, d);
                R.s32(v0, kOverlapDecision);
                if (d == kOverlapDecision)
                    return no(E_AlreadyRunning);
                R.s32(v0, kSupportDecision);
                if (d == kSupportDecision)
                    return no(E_AlreadyRunning);
            }
            hit(E_Eligible);
            R.s32(v0, 1u);
            return finish();
        }
        // =============================================================================================================
        // 0x918D80 Pes6AiJob_MainPresser (team job, list 2 phase E2; no arguments)
        //   The team without the ball sends one centre-back out to the ball (decision 51), only when it is urgent:
        //   1. the gate G (as the overlap runner); fails -> 0xCB52AE cleared;
        //   2. urgent = a breakaway flag of the attacking side, or 0xCB5308 = 5 (no blockers), or the carrier has room
        //      (0xCB5397), or the defending team has a sweeper (a player in role 4); none -> cleared;
        //   3. the ball already in the defending team's attacking zone (0x98F4A0) -> nothing changes; not every
        //      dangerous attacker marked (0xCB53C5 = 0) -> cleared;
        //   4. the carrier (or, ball loose, the attacking side's first man to the ball): the ball's predicted point
        //      (0x5926E6 ticks ahead) must be central: |z| <= 5160 when his opponents are flagged as broken through,
        //      else <= 4392 with a sweeper, else <= 3368 and only with fewer than 3 players in the cone ahead of
        //      him (0x990590, reach |x| / 2 + 1536); otherwise nothing changes;
        //   5. the defending team's phase not 4 (wide and deep); nobody of it already pressing (decision 51);
        //   6. among its 10 outfield players the candidates (0x9192A0: centre-backs, role < 8, class 7, not the first
        //      man, not marking a threat >= 2, not on a run, within 8729 of the ball's z, not in 45), the lowest score
        //      = +0x110 (his time to the ball) - d * |d|, d = how far the ball is ahead of him toward the opponents'
        //      goal (so the deepest, goal-side man is favoured), below 13465 squared (unsigned compare);
        //   7. he goes into 0xCB52AE unless decision 51's end test (0x915660) fires; no candidate -> unchanged.
        enum PresserPath : int
        {
            P_KeeperHolds, P_NotInPlay, P_Warmup, P_Sweeper, P_Break, P_RunnersClear, P_CarrierSpace, P_NoUrgency,
            P_BallUpfield, P_NotAllCovered, P_Owner, P_NoOwner, P_BreakZone, P_SweeperZone, P_ConeZone, P_Crowded,
            P_TooWide, P_Phase4, P_AlreadyPressing, P_Candidate, P_SlowHalf, P_HugeScore, P_Better, P_NoneFound,
            P_RunWouldEnd, P_Chosen, P_Count
        };
        const char *const kPresserNames[P_Count] = {
            "keeperHolds", "notInPlay", "warmup", "sweeper", "break", "runnersClear", "carrierSpace", "noUrgency",
            "ballUpfield", "notAllCovered", "owner", "noOwner", "breakZone", "sweeperZone", "coneZone", "crowded",
            "tooWide", "phase4", "alreadyPressing", "candidate", "slowHalf", "hugeScore", "better", "noneFound",
            "runWouldEnd", "chosen"};
        uint64_t g_presserHits[P_Count];
        const Coverage g_presserCov{"0x918D80 Pes6AiJob_MainPresser", kPresserNames, g_presserHits, P_Count};
        Result mainPresser(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::PresserTuning &T = ai::presserTuning();
            const uint32_t sp = g.sp() - 80u;
            if (!Guest::isPlainRam(sp, 80u))
                return Result::Declined;
            auto hit = [](int path) { ++g_presserHits[path]; };
            // footprint: the prologue (frame of 80: ra, s0-s3 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 64, g.reg64(ra));
            g.write128(sp + 48, g.reg128(s3));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));

            // the epilogue (0x919280)
            auto finish = [&]() -> Result {
                R.u64(ra, g.read<uint64_t>(sp + 64));
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 80u);
                c->branch_pc = 0x00919294u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto clearTask = [&]() -> Result {
                R.s32(v1, 0x00CB0000u); // footprint
                g.write<uint8_t>(kPressTask, 0);
                return finish();
            };

            // 1. the gate G (the flag in v1, joined at 0x918DAC)
            const uint8_t keeperHolds = g.read<uint8_t>(kKeeperHolds);
            R.ze32(v1, keeperHolds);
            R.u64(s0, 0);
            if (keeperHolds != 0u)
            {
                hit(P_KeeperHolds);
                R.u64(v1, 0);
            }
            else
            {
                PES6_CALL(fnInPlay, 0x918DC4u);
                if (R(v0) == 0u)
                {
                    hit(P_NotInPlay);
                    R.u64(v1, 0);
                    PES6_BACK(0x918DD4u, 0x918DACu);
                }
                else
                {
                    const uint8_t warmup = g.read<uint8_t>(kThreatWarmup), warmupMin = g.read<uint8_t>(kThreatWarmupMin);
                    R.ze32(a0, warmup);
                    R.ze32(v1, warmupMin);
                    R.u64(at, warmup < warmupMin ? 1u : 0u);
                    if (warmup >= warmupMin)
                    {
                        R.u64(v1, 1u);
                        PES6_BACK(0x918E00u, 0x918DACu);
                    }
                    else
                    {
                        hit(P_Warmup);
                        R.u64(v1, 0);
                        PES6_BACK(0x918DF8u, 0x918DACu);
                    }
                }
            }
            if (R(v1) == 0u)
                return clearTask();

            // 2. the defending team: a sweeper? Urgent?
            R.s32(a0, 1u);
            PES6_CALL(fnFirstOutfield, 0x918E08u);
            const uint32_t first = R.u32(v0);
            R.ze32(a0, g.read<uint8_t>(first + 0x00u));
            R.u64(s1, R(v0));
            R.s32(a1, T.sweeperRole);
            PES6_CALL(fnTeamMateByRole, 0x918E18u);
            if (R(v0) != 0u)
            {
                hit(P_Sweeper);
                R.s32(s0, 1u);
            }
            {
                const uint8_t side = g.read<uint8_t>(first + kSide);
                const uint32_t breakPtr = g.read<uint32_t>(kBreakState);
                const uint8_t broken = g.read<uint8_t>(breakPtr + (side ^ 1u));
                R.u64(a0, side ^ 1u); // footprint
                R.ze32(v1, broken);
                bool urgent = broken != 0u;
                if (urgent)
                    hit(P_Break);
                else
                {
                    const uint8_t runnersClear = g.read<uint8_t>(kRunnersClear);
                    R.s32(a0, 5u);
                    R.ze32(v1, runnersClear);
                    urgent = runnersClear == 5u;
                    if (urgent)
                        hit(P_RunnersClear);
                    else
                    {
                        const uint8_t space = g.read<uint8_t>(kCarrierSpace);
                        R.ze32(v1, space);
                        urgent = space != 0u;
                        if (urgent)
                            hit(P_CarrierSpace);
                        else
                            urgent = R(s0) != 0u;
                    }
                }
                if (!urgent)
                {
                    hit(P_NoUrgency);
                    return clearTask();
                }
            }

            // 3. the ball already up the pitch: nothing changes; somebody dangerous unmarked: nobody
            R.u64(a0, R(s1));
            PES6_CALL(fnBallInAttackZone, 0x918E80u);
            if (R(v0) != 0u)
            {
                hit(P_BallUpfield);
                return finish();
            }
            {
                const uint8_t allCovered = g.read<uint8_t>(kAllCovered);
                R.ze32(v1, allCovered);
                if (allCovered == 0u)
                {
                    hit(P_NotAllCovered);
                    return clearTask();
                }
            }

            // 4. the carrier (the ball loose: the attacking side's first man to the ball) and the ball's next point
            {
                const uint8_t owner = g.read<uint8_t>(kBallOwner);
                R.ze32(v1, owner);
                uint32_t man = owner; // the id, in a0
                if (owner != 0u)
                {
                    hit(P_Owner);
                    R.u64(a0, owner);
                }
                else
                {
                    hit(P_NoOwner);
                    const uint8_t side = g.read<uint8_t>(R.u32(s1) + kSide);
                    R.s32(a1, (side ^ 1u) << 1);
                    man = g.read<uint8_t>(kFirstMan + ((side ^ 1u) << 1));
                    R.ze32(a0, man);
                }
                R.s32(v1, 255u);
                uint32_t idx = 1u;
                if (man != 255u)
                {
                    R.s32(v1, 23u);
                    c->lo = uint64_t(int64_t(int32_t(man) / 23));
                    c->hi = uint64_t(int64_t(int32_t(man) % 23));
                    R.u64(a1, c->hi);
                    idx = R.u32(a1);
                }
                else
                    R.s32(a1, 1u);
                R.s32(v1, kRecords); // footprint
                R.s32(a0, kRecords + idx * kRecordStride);
                if (owner == 0u)
                    PES6_BACK(0x9190C0u, 0x918EF0u);
            }
            const uint32_t carrier = R.u32(a0);
            // the ball's predicted point central enough (registers as 0x918F0C)
            auto central = [&](float width) -> bool {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint8_t ahead = g.read<uint8_t>(kPredictAhead);
                R.s32(a0, ball); // footprint
                c->f[0] = g.read<float>(ball + 4u * ahead + kBallPathZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.u64(v1, bitsOf(width));
                R.fbits(0, bitsOf(width));
                const bool ok = FPU_C_OLE_S(c->f[1], c->f[0]);
                R.fcc(ok);
                if (!ok)
                    hit(P_TooWide);
                return ok;
            };
            {
                const uint8_t side = g.read<uint8_t>(carrier + kSide);
                const uint32_t breakPtr = g.read<uint32_t>(kBreakState);
                const uint8_t broken = g.read<uint8_t>(breakPtr + (side ^ 1u));
                R.u64(a1, side ^ 1u); // footprint
                R.ze32(v1, broken);
                if (broken != 0u)
                {
                    hit(P_BreakZone);
                    if (!central(T.breakWidth))
                        return finish();
                }
                else if (R(s0) != 0u)
                {
                    hit(P_SweeperZone);
                    if (!central(T.sweeperWidth))
                        return finish();
                }
                else
                {
                    hit(P_ConeZone);
                    // the cone's reach: |x| / 2 + 1536
                    const int32_t xi = FPU_CVT_W_S(g.read<float>(carrier + kX));
                    R.fbits(0, uint32_t(xi));
                    uint32_t ax = uint32_t(xi), half;
                    if (int32_t(ax) <= 0)
                    {
                        ax = 0u - ax;
                        half = uint32_t(int32_t(ax) >> 1);
                    }
                    else
                        half = uint32_t(int32_t(ax) >> 1);
                    if (int32_t(ax) < 0)
                        half = uint32_t(int32_t(ax + 1u) >> 1);
                    R.s32(v1, ax);
                    R.ze32(a1, g.read<uint16_t>(carrier + kHeading));
                    const uint32_t reach = half + uint32_t(T.coneBase);
                    R.s32(v0, reach);
                    R.s32(a3, g.read<uint32_t>(carrier + kField124));
                    R.u64(a2, R(v0) & 0xFFFFu);
                    R.s32(t0, 1u);
                    PES6_CALL(fnConeCount, 0x918FDCu);
                    R.u64(v1, R(v0) & 0xFFu);
                    R.u64(at, int64_t(R(v1)) < int64_t(T.coneMax) ? 1u : 0u);
                    if (R(at) == 0u)
                    {
                        hit(P_Crowded);
                        return finish();
                    }
                    if (!central(T.narrowWidth))
                        return finish();
                }
            }

            // 5. the defending team's phase; then its candidates
            R.s32(a0, 1u);
            PES6_CALL(fnFirstOutfield, 0x91902Cu);
            R.ze32(a0, g.read<uint8_t>(R.u32(v0) + 0x00u));
            PES6_CALL(fnPhaseOf, 0x919034u);
            R.u64(a0, R(v0) & 0xFFu);
            R.s32(v1, 5u);
            if (R(a0) != 5u)
            {
                R.s32(v1, 4u);
                if (R(a0) == 4u)
                {
                    hit(P_Phase4);
                    return finish();
                }
            }
            R.s32(v0, T.startScore & 0xFFFF0000u); // footprint
            R.s32(a0, 1u);
            R.u64(s1, T.startScore);
            R.u64(s2, 0);
            PES6_CALL(fnFirstOutfield, 0x9190D4u);
            R.u64(s0, R(v0));
            R.u64(s3, 0);
            for (;;)
            {
                R.u64(a0, R(s0));
                PES6_CALL(fnOnPitch, 0x9190E4u);
                if (R(v0) != 0u)
                {
                    const uint32_t q = R.u32(s0);
                    const uint8_t d = g.read<uint8_t>(q + kDecision);
                    R.ze32(a0, d);
                    R.s32(v1, kPressDecision);
                    if (d == kPressDecision)
                    {
                        hit(P_AlreadyPressing);
                        return finish();
                    }
                    R.u64(a0, R(s0));
                    PES6_CALL(fnPressCandidate, 0x919184u);
                    R.u64(v1, R(v0) & 0xFFu);
                    if (R(v1) == 0u)
                        PES6_BACK(0x919190u, 0x91910Cu);
                    else
                    {
                        // 6. the score: his time to the ball - d * |d|
                        hit(P_Candidate);
                        const int32_t dirS = g.read<int16_t>(q + kDir);
                        R.s32(a0, uint32_t(dirS));
                        c->f[2] = g.read<float>(q + kX);
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        R.s32(v1, ball);
                        R.fbits(1, uint32_t(dirS));
                        c->f[0] = g.read<float>(ball + 0x10u);
                        c->f[1] = FPU_CVT_S_W(dirS);
                        FPU_SET_ACC(c, FPU_MUL_S(c->f[0], c->f[1]));
                        c->f[4] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[1])); // d
                        uint32_t ad = uint32_t(FPU_CVT_W_S(c->f[4]));
                        if (int32_t(ad) <= 0)
                            ad = 0u - ad;
                        R.fbits(0, ad);
                        const uint32_t time = g.read<uint32_t>(q + kBallTime);
                        R.s32(v1, time);
                        c->f[3] = FPU_CVT_S_W(int32_t(ad)); // |d|
                        if (int32_t(time) >= 0)
                        {
                            R.fbits(0, time);
                            c->f[2] = FPU_CVT_S_W(int32_t(time));
                        }
                        else // (unsigned to float)
                        {
                            hit(P_SlowHalf);
                            R.s32(a0, time >> 1);
                            R.u64(v1, R(v1) & 1u);
                            R.u64(a0, R(a0) | R(v1));
                            R.fbits(0, R.u32(a0));
                            c->f[2] = FPU_CVT_S_W(int32_t(R.u32(a0)));
                            c->f[2] = FPU_ADD_S(c->f[2], c->f[2]);
                        }
                        R.fbits(1, 0u);
                        R.s32(v1, 0x4F000000u);
                        R.fbits(0, 0x4F000000u); // 2^31
                        FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[2]));
                        c->f[1] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[3]));
                        const bool huge = FPU_C_OLE_S(c->f[0], c->f[1]);
                        R.fcc(huge);
                        if (huge) // (float to unsigned)
                        {
                            hit(P_HugeScore);
                            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                            R.s32(v1, 0x80000000u);
                            const int32_t w = FPU_CVT_W_S(c->f[0]);
                            R.fbits(0, uint32_t(w));
                            R.s32(a0, uint32_t(w));
                            R.u64(a0, R(a0) | R(v1));
                        }
                        else
                        {
                            const int32_t w = FPU_CVT_W_S(c->f[1]);
                            R.fbits(0, uint32_t(w));
                            R.s32(a0, uint32_t(w));
                        }
                        R.u64(at, R(a0) < R(s1) ? 1u : 0u);
                        if (R(at) != 0u)
                        {
                            hit(P_Better);
                            R.ze32(s2, g.read<uint8_t>(q + 0x00u));
                            R.u64(s1, R(a0));
                            PES6_BACK(0x91926Cu, 0x91910Cu);
                        }
                        else
                            PES6_BACK(0x919260u, 0x91910Cu);
                    }
                }
                R.s32(s3, R.u32(s3) + 1u);
                R.u64(v1, int64_t(R(s3)) < 10 ? 1u : 0u);
                R.s32(s0, R.u32(s0) + kRecordStride);
                if (R(v1) == 0u)
                    break;
                PES6_BACK(0x919114u, 0x9190E4u);
            }
            if (R(s2) == 0u)
            {
                hit(P_NoneFound);
                return finish();
            }
            // 7. unless decision 51 would end at once
            {
                const uint32_t id = uint32_t(R(s2) & 0xFFu);
                R.u64(v1, id);
                R.s32(v0, 255u);
                uint32_t idx = 1u;
                if (id != 255u)
                {
                    R.s32(v0, 23u);
                    c->lo = uint64_t(int64_t(int32_t(id) / 23));
                    c->hi = uint64_t(int64_t(int32_t(id) % 23));
                    R.u64(a0, c->hi);
                    idx = R.u32(a0);
                }
                else
                    R.s32(a0, 1u);
                R.s32(v1, idx * 576u); // footprint
                R.s32(v0, kRecords);
                R.s32(a1, kPressDecision);
                R.s32(a0, kRecords + idx * kRecordStride);
            }
            PES6_CALL(fnRunWouldEnd, 0x919164u);
            if (R(v0) != 0u)
            {
                hit(P_RunWouldEnd);
                return finish();
            }
            hit(P_Chosen);
            R.s32(v1, 0x00CB0000u); // footprint
            g.write<uint8_t>(kPressTask, uint8_t(R(s2)));
            PES6_BACK(0x919278u, 0x91917Cu);
            return finish();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiJobsRewrites()
    {
        struct Def
        {
            const char *name;
            uint32_t addr;
            RewriteFn fn;
            uint32_t returns;
        };
        const Def defs[] = {
            {"Pes6AiJob_OverlapRunner", 0x00918780u, &overlapRunner, 0},
            {"Pes6AiJob_OverlapEligible", 0x0091A380u, &overlapEligible, 4},
            {"Pes6AiJob_MainPresser", 0x00918D80u, &mainPresser, 0},
        };
        for (const Def &d : defs)
        {
            Rewrite r{d.name, "aiteam", d.addr, d.fn, false, 4000000, 200000, 1024, d.returns, {}};
            r.image = "training_free";
            r.wholeRam = true;
            add(r);
        }
    }
}
