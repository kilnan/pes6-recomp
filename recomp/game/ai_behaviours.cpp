// The original AI's behaviours (one per decision +0x1DD, table 0xCA9DF0), rewritten readable (docs/GAME_AI.md §13,
// docs/REWRITE.md §30), group aibhv (part of the "Classic AI, deciphered" variant PES6_REWRITE=aiclassic):
//   0xC66F20  Pes6AiBhv_HoldAttackingShape (decision 8, the attacking rest)
//   0x98BE90  Pes6AiBhv_GoToBall           (decision 37, wrapper of the ball-chasing core 0x970590)
//   0xC68B80  Pes6AiBhv_GoalKick           (decision 4, a goal kick: restart 6)
//   0x98D350  Pes6AiBhv_HoldDefensiveShape (decision 36, the defensive rest)
//   0x912460  Pes6AiMark_Spot              (man-marking: the smoothed distance and the spot, training_free)
//   0x90CDF0  Pes6AiMark_Distance          (man-marking: the distance goal-side of the man, training_free)
//
// How it is written: as ai_team.cpp. The logic reads as the game does it; every call goes through the function table,
// every backward branch is a real checkpoint, the frame and the callee-saved registers are the original's at every
// call. These behaviours can end in an empty function (0x9045E0) or a getter, so the scratch registers the original
// writes are mirrored everywhere ("footprint" lines, no game logic).
#include "ai_behaviours.h"
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        HoldShapeTuning g_holdShape;
        DefensiveRestTuning g_defRest;
        MarkingTuning g_marking;
    }
    MarkingTuning &markingTuning() { return g_marking; }
    HoldShapeTuning &holdShapeTuning() { return g_holdShape; }
    DefensiveRestTuning &defensiveRestTuning() { return g_defRest; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kWithoutBall = 0x00591E67u; // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kFirstMan = 0x00591E4Fu;    // u8[2][2]: per side the first man to the ball (+ 2 * side)
        constexpr uint32_t kBallOwner = 0x00591E4Cu;   // u8: the id on the ball, 0 = none
        constexpr uint32_t kGameMode = 0x00591C09u;    // u8: 5 = a special mode
        constexpr uint32_t kSetPiece = 0x00591F24u;    // u8: the restart under way (1 free kick, 2 throw-in, 3 corner, 6 goal kick)
        constexpr uint32_t kLineX = 0x00591E90u;       // float[2] by side: the side's offside line (0x907230)
        constexpr uint32_t kThirdDeepestX = 0x00591EE0u; // float[2] by side: the third-deepest player's x (0x907230)
        constexpr uint32_t kLineDefender = 0x00591EE8u;  // u8[2] by side: the id of the line defender (0x907230)
        constexpr uint32_t kLineHeight = 0x00CB530Eu;    // s16[2] by side: the defending line height (0x906220)
        constexpr uint32_t kThreatWarmup = 0x00CB52C8u;  // u8: counts up in 0x911160 (the jobs' gate G)
        constexpr uint32_t kThreatWarmupMin = 0x005926ECu; // u8
        constexpr uint32_t kRunnersClear = 0x00CB5308u;  // u8: 0x905AE0's "fewer than 2 blockers" timer
        constexpr uint32_t kBreakState = 0x003E7A08u;    // *(gp - 31080): per side breakaway flags [0..1], timers [2..3], +4 a state
        constexpr uint32_t kBallPtr = 0x003E7574u;       // *(gp - 32252): the ball object
        constexpr uint32_t kRecords = 0x0058E5B0u;
        constexpr uint32_t kPointX = 0x00CB531Cu, kPointZ = 0x00CB5320u, kPointDir = 0x00CB5324u; // positioning output
        // the player record's behaviour fields
        constexpr uint32_t kSubStep = 0x1DEu;   // u8: the behaviour's sub-step
        constexpr uint32_t kSpacingId = 0x1E4u; // u32: the player 0x914430 keeps the point away from
        constexpr uint32_t kChannelSet = 0x201u, kChaseMode = 0x20Fu, kChaseStep = 0x210u, kChaseTimer = 0x20Eu;

        // the functions they call
        constexpr uint32_t fnEndDecision = 0xC6A440u;  // the decision ends: free the team task, pick the rest decision
        constexpr uint32_t fnOffBallPoint = 0x912D50u; // (p, 0): the off-ball point with the ball (aipos)
        constexpr uint32_t fnKeepApart = 0x914430u;    // (p, 2048, &p->spacingId): the point kept away from a player
        constexpr uint32_t fnRunTo = 0x9842D0u;        // (p, x, z): run there
        constexpr uint32_t fnRescale = 0x288670u;      // (v, base)
        constexpr uint32_t fnRandom = 0xBBB8C0u;       // (n): 0 .. n-1
        constexpr uint32_t fnBallInAttackZone = 0x98F4A0u; // (p): the ball (as p's team sees it) past +-3008 ahead
        constexpr uint32_t fnStayUpHook = 0x9045E0u;   // (p): empty in this build (jr ra)
        constexpr uint32_t fnMode5Clamp = 0xB29640u;   // mode 5: keep the point 512 short of the offside line
        constexpr uint32_t fnClearMarked = 0x90BA30u;  // (p): +0x1D5 = 0 (stop marking)
        constexpr uint32_t fnIsBallMan = 0xA0DD50u;    // (p): p is his side's first man or one of the two support men
        constexpr uint32_t fnInPlay = 0xA07B40u;       // the ball in play
        constexpr uint32_t fnChaseBall = 0x970590u;    // (p): the ball-chasing core of decision 37
        constexpr uint32_t fnPlayInOwnHalf = 0x98F7E0u; // (p): the play (ball and reference point) in p's half
        constexpr uint32_t fnHeadingDistance = 0x9B3070u; // (a, b): the u16 angle between two headings
        constexpr uint32_t fnOpponentTouched = 0xA09950u; // the last touch 0x591E19 is not on p's side
        constexpr uint32_t fnLerpTenths = 0x983610u;   // f0 = lerp(f12, f13, f14 / 10), f14 clamped to 0..10
        constexpr uint32_t fnDefensivePoint = 0x912530u; // (p, 0): the off-ball point without the ball (aipos)
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;      // (p): the player takes part
        constexpr uint32_t fnPhaseOf = 0x98ED30u;      // (id): MatchPlayer::teamPhase
        constexpr uint32_t fnMarkDistance = 0x90CDF0u; // (marker, man, phase)
        constexpr uint32_t fnMarkPoint = 0x90BD80u;    // (marker, man record, distance, phase): the marking spot
        constexpr uint32_t fnTightMarking = 0x98F220u; // (p): mark tighter
        constexpr uint32_t fnRestartPositioning = 0x96D1A0u; // (p): the restart layouts (2 free kick, 3 throw-in, 1 corner, 4 goal kick)

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, s0 = 16, s1 = 17, s2 = 18, f20 = 20,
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

        // coverage of the paths (unit tests)
        enum HoldPath : int
        {
            H_HasBall, H_FirstManLost, H_DeepEnough, H_Central, H_SpecialFlag, H_Dice, H_DiceFail, H_ZoneLoose,
            H_ZoneNo, H_StaysUp, H_TracksBack, H_FirstTick, H_Mode5, H_Mode5Clamp, H_Count
        };
        const char *const kHoldNames[H_Count] = {"hasBall", "firstManLost", "deepEnough", "central", "specialFlag",
                                                 "dice", "diceFail", "zoneLoose", "zoneNo", "staysUp", "tracksBack",
                                                 "firstTick", "mode5", "mode5Clamp"};
        uint64_t g_holdHits[H_Count];
        const Coverage g_holdCov{"0xC66F20 Pes6AiBhv_HoldAttackingShape", kHoldNames, g_holdHits, H_Count};

        // =============================================================================================================
        // 0xC66F20 Pes6AiBhv_HoldAttackingShape (decision 8; a0 = the player)
        //   The attacking rest: stand on the off-ball point of the team with the ball (0x912D50), kept away from a
        //   nearby player (0x914430), and run there. When the team has just lost the ball: the first man to the ball
        //   gives the decision up at once (0xC6A440 picks 36, the defensive rest); a forward who is far up the pitch
        //   (goal direction * x > 7961, |z| < 4392) may stay up instead of tracking back: always with the squad flag
        //   +0x7A bit 7, otherwise on a dice (rand(50 - attack/5 + 5 * flag +0x7E bit 7) < 25), and only while the
        //   ball (as his team sees it) is in his attacking zone and loose. Otherwise the decision ends.
        Result holdAttackingShape(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::HoldShapeTuning &T = ai::holdShapeTuning();
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_holdHits[path]; };
            // footprint: the prologue (frame of 64: ra, s0-s2 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            const uint8_t team = g.read<uint8_t>(p + 0x12u);
            const uint8_t withoutBall = g.read<uint8_t>(kWithoutBall + team);
            R.s32(v0, 1u); // footprint
            R.ze32(a1, team);
            R.ze32(v1, withoutBall);
            R.u64(s2, R(a0));
            bool position = withoutBall != 1u; // the team has the ball: straight to the point
            if (!position)
            {
                // the ball was just lost: the first man to the ball gives the decision up
                const uint8_t side = g.read<uint8_t>(p + 0x13u), id = g.read<uint8_t>(p + 0x00u);
                const uint8_t firstMan = g.read<uint8_t>(kFirstMan + 2u * side);
                R.s32(v1, 2u * side); // footprint
                R.ze32(a1, id);
                R.ze32(v0, firstMan);
                R.u64(s1, 0);
                if (id == firstMan)
                {
                    hit(H_FirstManLost);
                    PES6_CALL(fnEndDecision, 0xC671BCu);
                    R.s32(s1, 1u);
                    PES6_BACK(0xC671C4u, 0xC66F78u);
                }
                // stay up the pitch? (a forward far up, central, by flag or dice, the ball loose in his zone)
                bool stays = false;
                {
                    const int16_t dirS = g.read<int16_t>(p + 0x14u);
                    const float x = g.read<float>(p + 0xE0u);
                    const float dirF = float(int32_t(dirS));
                    const float ahead = ps2::mul(dirF, x);
                    R.s32(v1, uint32_t(int32_t(dirS))); // footprint
                    R.s32(v0, 0x45F8C800u);
                    c->f[1] = x;
                    R.fbits(0, 0x45F8C800u);
                    c->f[2] = ahead;
                    R.fcc(ahead <= T.stayUpDepth);
                    bool candidate = false;
                    if (!(ahead <= T.stayUpDepth))
                    {
                        hit(H_DeepEnough);
                        const float z = g.read<float>(p + 0xE8u);
                        int32_t zi = FPU_CVT_W_S(z);
                        if (zi <= 0)
                            zi = -zi;
                        const float az = FPU_CVT_S_W(zi);
                        R.s32(v0, uint32_t(zi)); // footprint
                        R.fbits(0, uint32_t(zi));
                        c->f[1] = az;
                        R.s32(v0, 0x45894000u);
                        R.fbits(0, 0x45894000u);
                        R.fcc(az < T.stayUpWidth);
                        if (az < T.stayUpWidth)
                        {
                            R.fbits(0, 0u); // footprint
                            R.fcc(ahead <= 0.0f);
                            candidate = !(ahead <= 0.0f);
                        }
                    }
                    if (candidate)
                    {
                        hit(H_Central);
                        const uint8_t slot = g.read<uint8_t>(p + 0x11u);
                        const uint32_t squad = kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
                        const uint8_t flags7A = g.read<uint8_t>(squad + 0x7Au);
                        R.s32(a1, slot * 105u); // footprint
                        R.s32(v0, kSquads + team * kSquadTeamStride);
                        R.s32(a0, slot * 840u);
                        R.s32(v1, team * kSquadTeamStride);
                        R.s32(s0, squad);
                        R.u64(v0, (flags7A >> 7) & 1u);
                        bool zoneTest = (flags7A & 0x80u) != 0u;
                        if (zoneTest)
                            hit(H_SpecialFlag);
                        else
                        {
                            R.ze32(v0, g.read<uint8_t>(squad + 0x81u));
                            R.s32(a1, 40u);
                            R.s32(a0, g.read<uint8_t>(squad + 0x81u) & 0x7Fu);
                            PES6_CALL(fnRescale, 0xC67058u);
                            const int32_t attack = int32_t(R.u32(v0));
                            const uint8_t flags7E = g.read<uint8_t>(squad + 0x7Eu);
                            const int32_t bonus = int32_t((flags7E >> 7) & 1u);
                            const int32_t n = T.stayUpDiceBase - attack / T.stayUpAttackDiv + 5 * bonus;
                            // footprint
                            c->lo = uint64_t(int64_t(int32_t(int64_t(0x66666667) * attack)));
                            c->hi = uint64_t(int64_t(int32_t((int64_t(0x66666667) * attack) >> 32)));
                            R.s32(a1, uint32_t(attack) >> 31);
                            R.u64(v0, uint64_t(flags7E) << 56);
                            R.u64(v1, uint64_t(bonus));
                            R.s32(v0, uint32_t(5 * bonus));
                            R.s32(a0, uint32_t(n));
                            PES6_CALL(fnRandom, 0xC6709Cu);
                            const bool dice = int32_t(R.u32(v0)) < T.stayUpDiceBelow;
                            R.s32(v0, dice ? 1u : 0u); // footprint
                            zoneTest = dice;
                            hit(dice ? H_Dice : H_DiceFail);
                            if (!dice)
                                R.u64(v0, 0);
                        }
                        if (zoneTest)
                        {
                            R.u64(a0, R(s2));
                            PES6_CALL(fnBallInAttackZone, 0xC671CCu);
                            if (R(v0) != 0u)
                            {
                                const uint8_t owner = g.read<uint8_t>(kBallOwner);
                                R.ze32(v0, owner); // footprint
                                stays = owner == 0u;
                            }
                            hit(stays ? H_ZoneLoose : H_ZoneNo);
                            R.u64(v0, stays ? 1u : 0u);
                            PES6_BACK(0xC671F4u, 0xC670BCu); // (both ways back to the decision; the loose way at 0xC671EC)
                        }
                    }
                    else
                        R.u64(v0, 0);
                }
                R.u64(v0, R(v0) & 0xFFu); // andi
                if (!stays)
                {
                    hit(H_TracksBack);
                    R.u64(a0, R(s2));
                    PES6_CALL(fnEndDecision, 0xC671FCu);
                    R.s32(s1, 1u);
                    PES6_BACK(0xC67204u, 0xC670C8u);
                }
                else
                    hit(H_StaysUp);
                if (R(s1) != 0u)
                {
                    R.u64(a0, R(s2));
                    PES6_CALL(fnStayUpHook, 0xC670D0u);
                    position = false;
                }
                else
                    position = true;
            }
            else
                hit(H_HasBall);
            if (position)
            {
                // ---- the off-ball point, kept away from a nearby player, and run there
                R.u64(a0, R(s2));
                R.u64(a1, 0);
                PES6_CALL(fnOffBallPoint, 0xC670E4u);
                const uint8_t step = g.read<uint8_t>(p + kSubStep);
                R.ze32(v1, step); // footprint
                R.s32(v0, 1u);
                if (step == 0u)
                {
                    hit(H_FirstTick);
                    R.s32(v0, 1u);
                    g.write<uint8_t>(p + kSubStep, 1);
                    g.write<uint32_t>(p + kSpacingId, 0);
                    PES6_BACK(0xC67210u, 0xC67104u);
                }
                const uint8_t mode = g.read<uint8_t>(kGameMode);
                R.ze32(v0, mode); // footprint
                R.s32(v1, 5u);
                bool clamp = false;
                if (mode == 5u)
                {
                    hit(H_Mode5);
                    PES6_CALL(fnMode5Clamp, 0xC67118u);
                    clamp = R(v0) != 0u;
                }
                if (clamp)
                {
                    // mode 5: never closer than 512 to the opponents' offside line
                    const uint8_t side = g.read<uint8_t>(p + 0x13u);
                    const float x = g.read<float>(kPointX), dir = g.read<float>(kPointDir);
                    const float line = g.read<float>(kLineX + 4u * (side ^ 1u));
                    const float xAhead = ps2::mul(x, dir), lineAhead = ps2::sub(ps2::mul(line, dir), 512.0f);
                    // footprint
                    R.s32(v0, kLineX + 4u * (side ^ 1u));
                    R.s32(v1, 0x44000000u);
                    R.ze32(a1, side);
                    R.s32(a0, kLineX);
                    c->f[0] = lineAhead;
                    c->f[1] = 512.0f;
                    c->f[2] = xAhead;
                    c->f[3] = dir;
                    c->f[4] = line;
                    R.fcc(xAhead <= lineAhead);
                    if (!(xAhead <= lineAhead))
                    {
                        hit(H_Mode5Clamp);
                        FPU_SET_ACC(c, FPU_ADD_S(0.0f, line));
                        c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(512.0f, dir));
                        g.write<float>(kPointX, c->f[0]);
                        R.s32(v0, 0x00CB0000u); // footprint
                    }
                }
                R.u64(a0, R(s2));
                R.s32(a1, uint32_t(T.keepApart));
                R.s32(a2, p + kSpacingId);
                PES6_CALL(fnKeepApart, 0xC67194u);
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[12] = g.read<float>(kPointX);
                c->f[13] = g.read<float>(kPointZ);
                R.u64(a0, R(s2));
                PES6_CALL(fnRunTo, 0xC671ACu);
            }
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 48));
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 64u);
            c->branch_pc = 0x00C67228u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x98BE90 Pes6AiBhv_GoToBall (decision 37; a0 = the player)
        //   Stop marking (+0x1D5 = 0), channel 3 off (+0x201 = 4); on the first tick reset the chase state (+0x20E
        //   timer, +0x20F mode, +0x210 step); count the timer down; while the player is still one of his side's three
        //   ball men (first man or a support man, 0xA0DD50) and the ball is in play, chase it (0x970590); else the
        //   decision ends (0xC6A440).
        uint64_t g_goHits[4];
        const char *const kGoNames[4] = {"firstTick", "timer", "chase", "end"};
        const Coverage g_goCov{"0x98BE90 Pes6AiBhv_GoToBall", kGoNames, g_goHits, 4};
        Result goToBall(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            R.s32(spr, sp); // footprint: the prologue (ra, s0)
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            PES6_CALL(fnClearMarked, 0x98BE9Cu);
            g.write<uint8_t>(p + kChannelSet, 4);
            const uint8_t step = g.read<uint8_t>(p + kSubStep);
            R.ze32(v0, step); // footprint
            if (step == 0u)
            {
                ++g_goHits[0];
                g.write<uint8_t>(p + kSubStep, 1);
                g.write<uint8_t>(p + kChaseMode, 0);
                g.write<uint8_t>(p + kChaseStep, 0);
                g.write<uint8_t>(p + kChaseTimer, 0);
                R.s32(v0, 1u); // footprint
                PES6_BACK(0x98BF08u, 0x98BEB8u);
            }
            const uint8_t timer = g.read<uint8_t>(p + kChaseTimer);
            R.ze32(v0, timer); // footprint
            if (timer != 0u)
            {
                ++g_goHits[1];
                g.write<uint8_t>(p + kChaseTimer, uint8_t(timer - 1u));
                R.s32(v0, timer - 1u); // footprint
            }
            R.u64(a0, R(s0));
            PES6_CALL(fnIsBallMan, 0x98BECCu);
            bool chase = R(v0) != 0u;
            if (chase)
            {
                PES6_CALL(fnInPlay, 0x98BEDCu);
                chase = R(v0) != 0u;
            }
            R.u64(a0, R(s0));
            if (chase)
            {
                ++g_goHits[2];
                PES6_CALL(fnChaseBall, 0x98BEECu);
            }
            else
            {
                ++g_goHits[3];
                PES6_CALL(fnEndDecision, 0x98BF10u);
                PES6_BACK(0x98BF18u, 0x98BEF4u);
            }
            R.u64(ra, g.read<uint64_t>(sp + 16)); // footprint: the epilogue
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x0098BF24u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0xC68B80 Pes6AiBhv_GoalKick (decision 4, given at a goal kick = restart 6; a0 = the player)
        //   While the goal kick is on, the restart positioning 0x96D1A0 (for decision 4: the goal-kick layout
        //   0x92BCA0, on the player's positioning turn); once it is taken, three more ticks (the sub-step counts 1, 2,
        //   3; at 4) and the decision ends.
        uint64_t g_gkHits[3];
        const char *const kGkNames[3] = {"afterKick", "ends", "goalKickOn"};
        const Coverage g_gkCov{"0xC68B80 Pes6AiBhv_GoalKick", kGkNames, g_gkHits, 3};
        Result goalKick(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 16u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 16u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            R.s32(spr, sp); // footprint: the prologue (ra)
            R.s32(v1, 0x00590000u);
            g.write64(sp + 0, g.reg64(ra));
            const uint8_t restart = g.read<uint8_t>(kSetPiece);
            R.ze32(a1, restart);
            R.s32(v1, 6u);
            if (restart == 6u)
            {
                ++g_gkHits[2];
                PES6_CALL(fnRestartPositioning, 0xC68BC8u);
                PES6_BACK(0xC68BD0u, 0xC68BC0u);
            }
            else
            {
                const uint8_t step = uint8_t(g.read<uint8_t>(p + kSubStep) + 1u);
                g.write<uint8_t>(p + kSubStep, step);
                const uint8_t now = g.read<uint8_t>(p + kSubStep);
                R.ze32(v1, now); // footprint
                R.s32(at, now < ai::kShortWaitTicks ? 1u : 0u);
                if (now >= ai::kShortWaitTicks)
                {
                    ++g_gkHits[1];
                    PES6_CALL(fnEndDecision, 0xC68BB8u);
                }
                else
                    ++g_gkHits[0];
            }
            R.u64(ra, g.read<uint64_t>(sp + 0)); // footprint: the epilogue
            R.s32(spr, sp + 16u);
            c->branch_pc = 0x00C68BDCu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
        // =============================================================================================================
        // 0x98D350 Pes6AiBhv_HoldDefensiveShape (decision 36; a0 = the player)
        //   The defensive rest. Ends (0xC6A440) when his team wins the ball (unless the last touch was the other
        //   side's, 0xA09950) or when he becomes his side's first man to the ball; except in break state 10 for a
        //   player in his own half facing within 12288 of the ball's direction. Otherwise: the defensive point
        //   (0x912530), then by sub-step:
        //     0 -> 1 (+0x1E0, the player to keep apart from, cleared);
        //     1: midfielders and forwards (role >= 10) never deeper than the line height 0xCB530E[side]; defenders
        //        go to sub-step 2 (the same clamp this tick);
        //     2: defenders never ahead of the line height, except the line defender (0x591EE8[side], roles 8-9,
        //        class 7) who may step up while the ball is owned or passed and lies beyond the third-deepest
        //        player; early in the possession (0xCB52C8 < 0x5926EC) the defenders below role 8 in their own half
        //        pull z 6/10 toward the ball;
        //     3: as 2 for x, z squeezed to (z + ball z) / 3; back to 2 when the other side's breakaway flag and
        //        0xCB5308 are clear;
        //   then the point kept 1024 from that player (0x914430) and the run (0x9842D0).
        enum DefPath : int
        {
            D_BreakState, D_BreakKeep, D_HasBallEnd, D_HasBallKeep, D_FirstManEnd, D_Sub0, D_Sub1, D_Sub1Clamp,
            D_ToSub2, D_Sub2, D_Sub3, D_AheadOfLine, D_NotLineDefender, D_LineDefender, D_StepUp, D_LineClamp,
            D_EarlyPull, D_SqueezeBack, D_OtherSub, D_Count
        };
        const char *const kDefNames[D_Count] = {"breakState", "breakKeep", "hasBallEnd", "hasBallKeep", "firstManEnd",
                                                "sub0", "sub1", "sub1Clamp", "toSub2", "sub2", "sub3", "aheadOfLine",
                                                "notLineDefender", "lineDefender", "stepUp", "lineClamp", "earlyPull",
                                                "squeezeBack", "otherSub"};
        uint64_t g_defHits[D_Count];
        const Coverage g_defCov{"0x98D350 Pes6AiBhv_HoldDefensiveShape", kDefNames, g_defHits, D_Count};
        Result holdDefensiveShape(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::DefensiveRestTuning &T = ai::defensiveRestTuning();
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_defHits[path]; };
            // footprint: the prologue (ra, s0)
            R.s32(spr, sp);
            R.s32(v0, 10u);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            const uint32_t breakPtr = g.read<uint32_t>(kBreakState);
            const uint32_t breakState = g.read<uint32_t>(breakPtr + 4u);
            R.s32(v1, breakState);
            R.u64(s0, R(a0));
            int entry = 0; // 0 = the end tests, 1 = straight to the point, 2 = the end
            if (breakState == 10u)
            {
                hit(D_BreakState);
                PES6_CALL(fnPlayInOwnHalf, 0x98D890u);
                if (R(v0) == 0u)
                    PES6_BACK(0x98D898u, 0x98D370u);
                else
                {
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    R.s32(v0, ball); // footprint
                    R.ze32(a1, g.read<uint16_t>(ball + 0x58u));
                    R.ze32(a0, g.read<uint16_t>(p + 0x118u));
                    PES6_CALL(fnHeadingDistance, 0x98D8A8u);
                    const uint32_t angle = R.u32(v0) & 0xFFFFu;
                    R.s32(v0, angle); // footprint
                    R.s32(at, angle < 12288u ? 1u : 0u);
                    if (angle >= 12288u)
                        PES6_BACK(0x98D8B8u, 0x98D370u);
                    else
                    {
                        hit(D_BreakKeep);
                        R.u64(v0, 0);
                        PES6_BACK(0x98D8C0u, 0x98D3B4u);
                        entry = 1;
                    }
                }
            }
            if (entry == 0)
            {
                const uint8_t team = g.read<uint8_t>(p + 0x12u);
                const uint8_t withoutBall = g.read<uint8_t>(kWithoutBall + team);
                R.ze32(v1, team); // footprint
                R.ze32(v0, withoutBall);
                bool checkFirstMan = true;
                if (withoutBall == 0u) // his team has the ball
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnOpponentTouched, 0x98D8C8u);
                    if (R(v0) != 0u)
                    {
                        hit(D_HasBallKeep);
                        PES6_BACK(0x98D8D0u, 0x98D38Cu);
                    }
                    else
                    {
                        hit(D_HasBallEnd);
                        R.u64(v0, 1u);
                        PES6_BACK(0x98D8D8u, 0x98D3B4u);
                        checkFirstMan = false;
                        entry = 2;
                    }
                }
                if (checkFirstMan)
                {
                    const uint8_t side = g.read<uint8_t>(p + 0x13u), id = g.read<uint8_t>(p + 0x00u);
                    const uint8_t firstMan = g.read<uint8_t>(kFirstMan + 2u * side);
                    R.s32(v1, 2u * side); // footprint
                    R.ze32(a0, id);
                    if (id != firstMan)
                    {
                        R.u64(v0, 0);
                        entry = 1;
                    }
                    else
                    {
                        hit(D_FirstManEnd);
                        R.u64(v0, 1u);
                        entry = 2;
                    }
                }
            }
            if (entry == 2)
            {
                R.u64(a0, R(s0));
                PES6_CALL(fnEndDecision, 0x98D8E0u);
            }
            else
            {
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(fnDefensivePoint, 0x98D3C0u);
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                const uint32_t lineAddr = kLineHeight + 2u * side;
                // the point vs the line height, as the original computes it (dir in f2 or f3)
                auto lineTest = [&](bool sub1, float &xAhead, float &lineAhead, float &lineF, int32_t &line) {
                    const float dir = g.read<float>(kPointDir), x = g.read<float>(kPointX);
                    line = g.read<int16_t>(lineAddr);
                    lineF = FPU_CVT_S_W(line);
                    xAhead = ps2::mul(x, dir);
                    lineAhead = ps2::mul(lineF, dir);
                    // footprint
                    R.s32(v0, lineAddr);
                    R.s32(v1, sub1 ? kLineHeight : side);
                    R.s32(a0, sub1 ? side : kLineHeight);
                    R.s32(v0, uint32_t(line));
                    if (sub1)
                    {
                        c->f[3] = dir;
                        c->f[2] = xAhead;
                        c->f[1] = lineF;
                        c->f[0] = lineAhead;
                        R.fcc(xAhead < lineAhead);
                    }
                    else
                    {
                        c->f[2] = dir;
                        c->f[1] = xAhead;
                        c->f[0] = lineAhead;
                        R.fcc(xAhead <= lineAhead);
                    }
                };
                // sub-steps 2 and 3: defenders never ahead of the line height, but the line defender may step up
                // (labels: the block at 0x98D4B8 for sub-step 2, its copy at 0x98D6B4 for 3)
                auto backLine = [&](bool sub3) -> Result {
                    float xAhead, lineAhead, lineF;
                    int32_t line;
                    lineTest(false, xAhead, lineAhead, lineF, line);
                    if (xAhead <= lineAhead)
                        return Result::Done;
                    hit(D_AheadOfLine);
                    const uint8_t ldId = g.read<uint8_t>(kLineDefender + side);
                    uint32_t idx = 1u;
                    R.s32(a0, 255u); // footprint
                    if (ldId != 255u)
                    {
                        R.s32(a0, 23u);
                        c->lo = uint64_t(int64_t(int32_t(ldId) / 23));
                        c->hi = uint64_t(int64_t(int32_t(ldId) % 23));
                        idx = ldId % 23u;
                    }
                    const uint32_t ldRec = kRecords + idx * 0x240u;
                    const uint8_t id = g.read<uint8_t>(p + 0x00u), ldRecId = g.read<uint8_t>(ldRec);
                    R.s32(a3, idx * 576u); // footprint
                    R.s32(a1, ldRec);
                    R.ze32(a0, id);
                    R.ze32(a3, ldRecId);
                    R.s32(a2, 1u);
                    bool clamp = true; // a2
                    if (id == ldRecId)
                    {
                        hit(D_LineDefender);
                        R.u64(a1, 0);
                        const uint8_t role = g.read<uint8_t>(p + 0x10u);
                        R.s32(a3, role < 8u ? 1u : 0u);
                        R.u64(a0, 1u);
                        bool notCandidate = role < 8u;
                        if (!notCandidate)
                        {
                            const uint8_t cls = g.read<uint8_t>(p + 0x16u);
                            R.ze32(a3, cls);
                            R.s32(a3, (cls ^ 7u) != 0u ? 1u : 0u);
                            notCandidate = cls != 7u;
                        }
                        bool stepUp = false;
                        if (!notCandidate)
                        {
                            const uint8_t owner = g.read<uint8_t>(kBallOwner);
                            R.u64(t2, 0); // footprint
                            R.ze32(a3, owner);
                            R.s32(t1, 1u);
                            R.s32(at, 0 < int32_t(owner) ? 1u : 0u);
                            R.u64(t0, 0);
                            bool owned = false;
                            if (owner > 0u)
                            {
                                R.s32(at, owner < 23u ? 1u : 0u);
                                if (owner < 23u)
                                {
                                    R.u64(t0, R(t1));
                                    owned = true;
                                }
                            }
                            if (owned)
                                PES6_BACK(sub3 ? 0x98D908u : 0x98D8F8u, sub3 ? 0x98D774u : 0x98D578u);
                            else
                            {
                                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                                R.s32(t0, ball);
                                PES6_BACK(sub3 ? 0x98D910u : 0x98D900u, sub3 ? 0x98D760u : 0x98D564u);
                                R.s32(a3, 1u); // footprint
                                const uint16_t action = g.read<uint16_t>(ball + 0x84u);
                                R.ze32(t0, action);
                                if (action != 1u)
                                    R.u64(t1, 0);
                            }
                            if (R(t1) != 0u) // owned or a pass under way: is the ball beyond the third-deepest?
                            {
                                const int16_t dirS = g.read<int16_t>(p + 0x14u);
                                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                                const float third = g.read<float>(kThirdDeepestX + 4u * side);
                                const float ballX = g.read<float>(ball + 0x10u);
                                const float dirF = FPU_CVT_S_W(int32_t(dirS));
                                const float thirdAhead = ps2::mul(dirF, third), ballAhead = ps2::mul(dirF, ballX);
                                R.s32(t1, uint32_t(int32_t(dirS))); // footprint
                                R.s32(t0, 4u * side);
                                R.s32(v1, ball);
                                R.s32(a3, kThirdDeepestX + 4u * side);
                                c->f[2] = dirF;
                                c->f[1] = thirdAhead;
                                c->f[0] = ballAhead;
                                R.fcc(thirdAhead < ballAhead);
                                if (thirdAhead < ballAhead)
                                {
                                    R.s32(t2, 1u);
                                    stepUp = true;
                                }
                            }
                            R.s32(v1, R(t2) != 0u ? 1u : 0u); // footprint
                            R.s32(v1, R.u32(v1) ^ 1u);
                            if (stepUp)
                                R.u64(a0, 0);
                        }
                        if (stepUp)
                        {
                            hit(D_StepUp);
                            R.u64(a2, 0);
                            clamp = false;
                        }
                        else
                            R.s32(a1, 1u);
                    }
                    else
                        hit(D_NotLineDefender);
                    if (clamp)
                    {
                        hit(D_LineClamp);
                        R.fbits(0, uint32_t(line));
                        c->f[0] = lineF;
                        R.s32(v0, 0x00CB0000u); // footprint
                        g.write<float>(kPointX, lineF);
                    }
                    return Result::Done;
                };
                uint8_t step = g.read<uint8_t>(p + kSubStep);
                R.ze32(v1, step); // footprint
                R.s32(v0, 3u);
                if (step != 3u)
                    R.s32(v0, 2u);
                if (step != 3u && step != 2u)
                    R.s32(v0, 1u);
                if (step == 0u)
                {
                    hit(D_Sub0);
                    g.write<uint32_t>(p + 0x1E0u, 0);
                    step = uint8_t(g.read<uint8_t>(p + kSubStep) + 1u);
                    R.s32(v0, step); // footprint
                    g.write<uint8_t>(p + kSubStep, step);
                    step = 1u;
                }
                if (step == 1u)
                {
                    hit(D_Sub1);
                    const uint8_t role = g.read<uint8_t>(p + 0x10u);
                    R.ze32(v0, role); // footprint
                    R.s32(at, role < T.midfieldRole ? 1u : 0u);
                    if (role < T.midfieldRole)
                    {
                        hit(D_ToSub2);
                        R.s32(v0, 2u);
                        PES6_BACK(0x98D8F0u, 0x98D41Cu);
                        g.write<uint8_t>(p + kSubStep, 2);
                    }
                    float xAhead, lineAhead, lineF;
                    int32_t line;
                    lineTest(true, xAhead, lineAhead, lineF, line);
                    if (xAhead < lineAhead)
                    {
                        hit(D_Sub1Clamp);
                        R.s32(v0, 0x00CB0000u); // footprint
                        g.write<float>(kPointX, lineF);
                    }
                }
                else if (step == 2u)
                {
                    hit(D_Sub2);
                    if (backLine(false) == Result::Resumed)
                        return Result::Resumed;
                    // early in the possession, the low-role defenders in their own half pull z toward the ball
                    const uint8_t role = g.read<uint8_t>(p + 0x10u);
                    R.ze32(v0, role); // footprint
                    R.s32(at, role < T.wideRole ? 1u : 0u);
                    if (role < T.wideRole)
                    {
                        const uint8_t warm = g.read<uint8_t>(kThreatWarmup), warmMin = g.read<uint8_t>(kThreatWarmupMin);
                        R.ze32(v1, warm); // footprint
                        R.ze32(v0, warmMin);
                        R.s32(at, warm < warmMin ? 1u : 0u);
                        if (warm < warmMin)
                        {
                            R.u64(a0, R(s0));
                            PES6_CALL(fnPlayInOwnHalf, 0x98D634u);
                            if (R(v0) != 0u)
                            {
                                hit(D_EarlyPull);
                                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                                R.s32(v1, ball); // footprint
                                R.s32(v0, bitsOf(T.ballZPull));
                                c->f[14] = T.ballZPull;
                                R.s32(v0, 0x00CB0000u);
                                c->f[13] = g.read<float>(ball + 0x18u);
                                c->f[12] = g.read<float>(kPointZ);
                                PES6_CALL(fnLerpTenths, 0x98D658u);
                                R.s32(v0, 0x00CB0000u); // footprint
                                g.write<float>(kPointZ, c->f[0]);
                            }
                        }
                    }
                }
                else if (step == 3u)
                {
                    hit(D_Sub3);
                    if (backLine(true) == Result::Resumed)
                        return Result::Resumed;
                    // squeeze toward the ball
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint32_t bp = g.read<uint32_t>(kBreakState);
                    const float z = g.read<float>(kPointZ), bz = g.read<float>(ball + 0x18u);
                    const float sum = FPU_ADD_S(z, bz);
                    const float nz = FPU_DIV_S(sum, T.squeezeDiv);
                    R.s32(a0, ball); // footprint
                    R.s32(v1, bp);
                    c->f[2] = bz;
                    R.s32(v0, 0x00CB0000u);
                    c->f[1] = sum;
                    c->f[0] = nz;
                    g.write<float>(kPointZ, nz);
                    const uint8_t otherFlag = g.read<uint8_t>(bp + (side ^ 1u));
                    R.ze32(v0, otherFlag); // footprint
                    if (otherFlag == 0u)
                    {
                        const uint8_t clear = g.read<uint8_t>(kRunnersClear);
                        R.ze32(v0, clear); // footprint
                        if (clear == 0u)
                        {
                            hit(D_SqueezeBack);
                            R.s32(v0, 2u);
                            g.write<uint8_t>(p + kSubStep, 2);
                        }
                    }
                }
                else
                    hit(D_OtherSub);
                // keep apart from a nearby player, run there
                R.u64(a0, R(s0));
                R.s32(a1, uint32_t(T.keepApart));
                R.s32(a2, p + 0x1E0u);
                PES6_CALL(fnKeepApart, 0x98D868u);
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[12] = g.read<float>(kPointX);
                c->f[13] = g.read<float>(kPointZ);
                R.u64(a0, R(s0));
                PES6_CALL(fnRunTo, 0x98D880u);
            }
            R.u64(ra, g.read<uint64_t>(sp + 16)); // footprint: the epilogue
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x0098D920u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
        // =============================================================================================================
        // 0x90CDF0 Pes6AiMark_Distance (a0 = the marker, a1 = the man's id, a2 = the marker's team phase) -> v0
        //   How far goal-side of his man a marker stands: 768 in open play and at corners; at throw-ins 896, at free
        //   kicks 896 - 2 x the marking ability (squad +0x6B above 20), both + |ball x - marker x| / 2 when the ball is
        //   nearer the marker's goal than he is; then, when 0x98F220 says so, (d + 128) / 2.
        enum MarkPath : int
        {
            M_OpenPlay, M_ThrowIn, M_ThrowInBehind, M_FreeKick, M_FreeKickBehind, M_OtherRestart, M_Tight, M_Count
        };
        const char *const kMarkNames[M_Count] = {"openPlay", "throwIn", "throwInBehind", "freeKick", "freeKickBehind",
                                                 "otherRestart", "tight"};
        uint64_t g_markHits[M_Count];
        const Coverage g_markCov{"0x90CDF0 Pes6AiMark_Distance", kMarkNames, g_markHits, M_Count};
        Result markDistance(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::MarkingTuning &T = ai::markingTuning();
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_markHits[path]; };
            // footprint: the prologue (ra, s0, s1, f20)
            R.s32(spr, sp);
            R.s32(v0, 0x00590000u);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            R.u64(s1, R(a0));
            g.write<float>(sp + 0, c->f[20]);
            uint32_t d = uint32_t(T.openPlay);
            R.u64(s0, d);
            const int16_t dirS = g.read<int16_t>(p + 0x14u);
            const uint8_t restart = g.read<uint8_t>(kSetPiece);
            R.s32(a0, uint32_t(int32_t(dirS)));
            R.ze32(v1, restart);
            R.fbits(0, uint32_t(int32_t(dirS)));
            const float dir = FPU_CVT_S_W(int32_t(dirS));
            c->f[20] = dir;
            // a set piece with the ball nearer the marker's goal than he is: + |dx| / 2
            auto ballBehind = [&](uint32_t base, int behindPath) {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const float x = g.read<float>(p + 0xE0u), bx = g.read<float>(ball + 0x10u);
                const float xAhead = ps2::mul(x, dir), bAhead = ps2::mul(bx, dir);
                c->f[3] = x; // footprint
                c->f[2] = bx;
                c->f[0] = xAhead;
                c->f[1] = bAhead;
                R.fcc(bAhead < xAhead);
                d = base & 0xFFFFu;
                R.u64(s0, d);
                if (bAhead < xAhead)
                {
                    hit(behindPath);
                    const float dx = FPU_SUB_S(bx, x);
                    int32_t v = FPU_CVT_W_S(dx);
                    R.fbits(0, uint32_t(v)); // footprint
                    if (v <= 0)
                        v = -v;
                    R.s32(v1, uint32_t(v));
                    const int32_t half = v / T.ballBehindDiv;
                    R.s32(v0, uint32_t(half) & 0xFFFFu);
                    R.s32(v0, d + (uint32_t(half) & 0xFFFFu));
                    d = (d + (uint32_t(half) & 0xFFFFu)) & 0xFFFFu;
                    R.u64(s0, d);
                }
            };
            if (restart == 0u || restart == 3u)
            {
                hit(M_OpenPlay);
                if (restart == 3u)
                    R.s32(v0, 3u); // footprint
            }
            else if (restart == 1u) // free kick
            {
                hit(M_FreeKick);
                const uint8_t team = g.read<uint8_t>(p + 0x12u), slot = g.read<uint8_t>(p + 0x11u);
                const uint32_t squad = kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
                R.ze32(a2, team); // footprint
                R.s32(a0, kSquads);
                R.ze32(v1, slot);
                R.s32(a1, 20u);
                R.s32(a2, team * 105u);
                R.s32(v1, team * kSquadTeamStride + kSquads);
                R.ze32(v0, g.read<uint8_t>(squad + 0x6Bu));
                R.s32(a0, g.read<uint8_t>(squad + 0x6Bu) & 0x7Fu);
                PES6_CALL(fnRescale, 0x90CEE8u);
                const uint32_t ability = R.u32(v0);
                const uint32_t base = uint32_t(T.setPiece) - uint32_t(T.freeKickAbility) * ability;
                R.s32(v1, base); // footprint
                R.s32(v0, g.read<uint32_t>(kBallPtr));
                ballBehind(base, M_FreeKickBehind);
            }
            else if (restart == 2u) // throw-in
            {
                hit(M_ThrowIn);
                R.s32(v0, g.read<uint32_t>(kBallPtr)); // footprint
                ballBehind(uint32_t(T.setPiece), M_ThrowInBehind);
            }
            else
            {
                hit(M_OtherRestart);
                R.s32(v0, 2u); // footprint
            }
            R.u64(a0, R(s1));
            PES6_CALL(fnTightMarking, 0x90CF54u);
            if (R(v0) != 0u)
            {
                hit(M_Tight);
                const int32_t v = int32_t(d & 0xFFFFu) + T.tightBase;
                R.s32(v0, d & 0xFFFFu); // footprint
                R.s32(v1, uint32_t(v));
                d = uint32_t(v / 2) & 0xFFFFu;
                R.u64(s0, d);
            }
            R.u64(v0, R(s0));
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 48));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            c->f[20] = g.read<float>(sp + 0);
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            R.s32(spr, sp + 64u);
            c->branch_pc = 0x0090CF94u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x912460 Pes6AiMark_Spot (a0 = the marker, a1 = the man's id)
        //   When the man takes part: the distance (0x90CDF0) smoothed into the marker's +0x1D2 ((old + new) / 2), then
        //   the spot goal-side of the man (0x90BD80: x = (man x + 3 x') / 4 - d * dir, z by his threat).
        uint64_t g_spotHits[2];
        const char *const kSpotNames[2] = {"manOnPitch", "manAway"};
        const Coverage g_spotCov{"0x912460 Pes6AiMark_Spot", kSpotNames, g_spotHits, 2};
        Result markSpot(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            // footprint: the prologue (ra, s0-s2)
            R.s32(spr, sp);
            R.s32(v0, 255u);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            R.u64(s2, R(a0));
            R.u64(s1, R(a1));
            const uint32_t manId = uint32_t(R(s1) & 0xFFu);
            R.u64(v1, manId);
            g.write128(sp + 0, g.reg128(s0));
            uint32_t idx = 1u;
            if (manId != 255u)
            {
                R.s32(v0, 23u); // footprint
                c->lo = uint64_t(int64_t(int32_t(manId) / 23));
                c->hi = uint64_t(int64_t(int32_t(manId) % 23));
                idx = manId % 23u;
                R.u64(a0, c->hi);
            }
            else
                R.s32(a0, 1u);
            const uint32_t man = kRecords + idx * 0x240u;
            R.s32(v1, idx * 9u); // footprint
            R.s32(v0, kRecords);
            R.s32(v1, idx * 576u);
            R.s32(s0, man);
            R.u64(a0, R(s0));
            PES6_CALL(fnOnPitch, 0x9124B8u);
            if (R(v0) == 0u)
                ++g_spotHits[1];
            else
            {
                ++g_spotHits[0];
                R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                PES6_CALL(fnPhaseOf, 0x9124C8u);
                R.u64(a1, R(s1));
                R.u64(a0, R(s2));
                R.u64(s1, R(v0) & 0xFFu);
                R.u64(a2, R(s1));
                PES6_CALL(fnMarkDistance, 0x9124DCu);
                const uint32_t dist = R.u32(v0) & 0xFFFFu;
                R.u64(a2, dist);
                const int32_t old = g.read<int16_t>(p + 0x1D2u);
                const int32_t sum = old + int32_t(dist);
                R.s32(v0, uint32_t(old)); // footprint
                R.s32(v1, uint32_t(sum));
                const int32_t smooth = sum / 2;
                R.s32(v0, uint32_t(smooth));
                g.write<int16_t>(p + 0x1D2u, int16_t(smooth));
                R.u64(a0, R(s2));
                R.u64(a1, R(s0));
                R.u64(a3, R(s1));
                PES6_CALL(fnMarkPoint, 0x91250Cu);
            }
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 48));
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 64u);
            c->branch_pc = 0x00912524u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiBehaviourRewrites()
    {
        struct Def
        {
            const char *name;
            uint32_t addr;
            RewriteFn fn;
        };
        const Def defs[] = {
            {"Pes6AiBhv_HoldAttackingShape", 0x00C66F20u, &holdAttackingShape},
            {"Pes6AiBhv_GoToBall", 0x0098BE90u, &goToBall},
            {"Pes6AiBhv_GoalKick", 0x00C68B80u, &goalKick},
            {"Pes6AiBhv_HoldDefensiveShape", 0x0098D350u, &holdDefensiveShape},
        };
        for (const Def &d : defs)
        {
            Rewrite r{d.name, "aibhv", d.addr, d.fn, false, 4000000, 200000, 1024, 0, {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        }
        const Def marking[] = {
            {"Pes6AiMark_Spot", 0x00912460u, &markSpot},
            {"Pes6AiMark_Distance", 0x0090CDF0u, &markDistance},
        };
        for (const Def &d : marking)
        {
            Rewrite r{d.name, "aibhv", d.addr, d.fn, false, 4000000, 200000, 1024, 4, {}};
            r.image = "training_free";
            r.wholeRam = true;
            add(r);
        }
    }
}
