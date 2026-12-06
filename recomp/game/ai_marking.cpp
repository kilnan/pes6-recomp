// Decision 39, man-marking, rewritten readable (docs/GAME_AI.md §13, docs/REWRITE.md §30), group aibhv (part of the
// "Classic AI, deciphered" variant PES6_REWRITE=aiclassic):
//   0x98C460  Pes6AiBhv_ManMark (decision 39: mark the man +0x1E8)
//
// How it is written: as ai_behaviours.cpp. The logic reads as the game does it; every call goes through the function
// table, every backward branch is a real checkpoint, the frame and the callee-saved registers are the original's at
// every call. Some callees are leaf functions (0x9143D0, 0x914390, 0x90BA50), so every scratch register the original
// writes is mirrored ("footprint" lines, no game logic).
#include "ai_marking.h"
#include "game_types.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        ManMarkTuning g_manMark;
    }
    ManMarkTuning &manMarkTuning() { return g_manMark; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kRecords = 0x0058E5B0u, kRecordStride = 0x240u; // the match players, by id % 23
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kFirstMan = 0x00591E4Fu; // u8[2][2]: per side the first man to the ball (+ 2 * side)
        constexpr uint32_t kSetPiece = 0x00591F24u; // u8: the restart under way (1 free kick, 2 throw-in, 3 corner, 6 goal kick)
        constexpr uint32_t kBallPtr = 0x003E7574u;  // *(gp - 32252): the ball object (+0x84 u16: 1 = a pass under way)
        constexpr uint32_t kPointX = 0x00CB531Cu, kPointZ = 0x00CB5320u; // positioning output
        // the player record's fields
        constexpr uint32_t kRole = 0x10u, kSlot = 0x11u, kTeam = 0x12u, kSide = 0x13u, kClass = 0x16u;
        constexpr uint32_t kClear1CE = 0x1CEu, kClear1D0 = 0x1D0u; // u16, cleared every tick [?]
        constexpr uint32_t kThreat = 0x1D4u;   // u8 (on the man): 0x911160's rating, 3 dangerous .. 0 none
        constexpr uint32_t kAssigned = 0x1D5u; // u8: the opponent the marking job assigned
        constexpr uint32_t kMarkType = 0x1D6u; // u8: the marking type (1..4 strict, by sub-step)
        constexpr uint32_t kMarkMode = 0x1D8u; // u8: the tactics' mode (2, 3 = tight)
        constexpr uint32_t kSubStep = 0x1DEu;  // u8: the behaviour's sub-step
        constexpr uint32_t kMan = 0x1E8u;      // s32: the man being marked
        constexpr uint32_t kScratch1EC = 0x1ECu, kScratch1F0 = 0x1F0u, kKeenness = 0x1F4u; // s32

        // the functions it calls
        constexpr uint32_t fnSetChannel = 0x9143D0u;    // (p, n, v): bit n of +0x208 = v (the "channels")
        constexpr uint32_t fnChannel = 0x914390u;       // (p, n): bit n of +0x208
        constexpr uint32_t fnInPlay = 0xA07B40u;        // the ball in play
        constexpr uint32_t fnEndMarking = 0x98AC30u;    // (p, 1): the marking ends (decision 40 in open play)
        constexpr uint32_t fnRescale = 0x288670u;       // (v, base)
        constexpr uint32_t fnShouldSwitch = 0x98CA50u;  // (p): switch to the newly assigned man +0x1D5
        constexpr uint32_t fnSetMarked = 0x90BA50u;     // (p, man, type): +0x1D5 = man, +0x1D6 = type
        constexpr uint32_t fnFreeToDrop = 0x910D80u;    // (man record): the man no longer needs marking
        constexpr uint32_t fnDefensivePoint = 0x912530u; // (p, 0): the off-ball point without the ball (aipos)
        constexpr uint32_t fnMarkSpot = 0x912460u;      // (p, man): the marking spot (aibhv)
        constexpr uint32_t fnRestartSpot = 0x98C060u;   // (p): the spot by the man at a throw-in (2) / corner (3)
        constexpr uint32_t fnRunTo = 0x9842D0u;         // (p, x, z): run there
        constexpr uint32_t fnMoveTo = 0x9840C0u;        // (p, x, z): the dead-ball move there (class 7 only)

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, s0 = 16, s1 = 17, s2 = 18, spr = 29, ra = 31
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
        // 0x98C460 Pes6AiBhv_ManMark (decision 39; a0 = the player)
        //   Man-marking: stay goal-side of the man +0x1E8. In order, every tick:
        //   1. channel 3 of +0x208 ("keep on him") is cleared, unless the man is the opponents' first man to the ball
        //      and rated a threat (+0x1D4 != 0), or a pass is under way, or there is no valid man (1..22);
        //   2. the marking ends (0x98AC30(p, 1): decision 40 in open play) when the marker himself became his side's
        //      first man to the ball with the ball in play, or his action class is 26 [?]; else +0x1CE/+0x1D0 cleared;
        //   3. (re)start when the sub-step is 0 or not the one his marking type wants (type 1 -> 5, 2 -> 7, 3 -> 6
        //      "in front", 4 -> 10): +0x1EC/+0x1F0 cleared, +0x1F4 = 40 + marking ability / 2 (at most 100); at a
        //      throw-in sub-step 2 and nothing else this tick, else the type's sub-step (1 without a type);
        //   4. by sub-step:
        //      2 / 3 (throw-in / corner): while that restart lasts the spot by the man (0x98C060), then run; no spot ->
        //        the end; the restart over -> sub-step 1, nothing this tick;
        //      1, 6, 7 and 5/10 (back to 1 when the type is no longer 1/4): mark. The marking is "tight" with the
        //        tactics mode 2/3 or a strict sub-step (5, 6, 7, 10). No man -> the end. 0x98CA50 says the job gave
        //        him another man -> +0x1E8 = +0x1D5 (type 2 becomes type 0, 0x90BA50). Then, unless channel 3 is set,
        //        he drops the man (the end) when: unassigned (+0x1D5 = 0), the man is free to drop (0x910D80), the man
        //        is harmless (threat 0), or the man is a threat 1 with loose marking, the marker's role below 8 and
        //        the ball in play. Otherwise the defensive point (0x912530) overridden by the marking spot (0x912460:
        //        goal-side of the man, the distance 0x90CDF0);
        //      any other (4, 8, 9 ...): only the run;
        //   5. the run to 0xCB531C/20: 0x9842D0 in play, 0x9840C0 at a dead ball.
        enum ManPath : int
        {
            MM_ClearChannel, MM_KeepChannel, MM_FirstManEnd, MM_ClassEnd, MM_Init, MM_KeenCap, MM_InitThrowIn,
            MM_InitStrict, MM_InitLoose, MM_Sub2, MM_Sub3, MM_RestartSpot, MM_RestartEnd, MM_RestartOver,
            MM_StrictLapsed, MM_Tight, MM_NoMan, MM_Switch, MM_SwitchType2, MM_Channel3, MM_Unassigned, MM_FreeToDrop,
            MM_Harmless, MM_LooseDrop, MM_Spot, MM_RunOnly, MM_Run, MM_DeadBallMove, MM_Count
        };
        const char *const kManNames[MM_Count] = {
            "clearChannel", "keepChannel", "firstManEnd", "classEnd", "init", "keenCap", "initThrowIn", "initStrict",
            "initLoose", "sub2", "sub3", "restartSpot", "restartEnd", "restartOver", "strictLapsed", "tight", "noMan",
            "switch", "switchType2", "channel3", "unassigned", "freeToDrop", "harmless", "looseDrop", "spot", "runOnly",
            "run", "deadBallMove"};
        uint64_t g_manHits[MM_Count];
        const Coverage g_manCov{"0x98C460 Pes6AiBhv_ManMark", kManNames, g_manHits, MM_Count};
        Result manMark(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::ManMarkTuning &T = ai::manMarkTuning();
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_manHits[path]; };
            // footprint: the prologue (frame of 64: ra, s0-s2 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s1, R(a0));

            // the epilogue (0x98CA38)
            auto finish = [&]() -> Result {
                R.u64(ra, g.read<uint64_t>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 64u);
                c->branch_pc = 0x0098CA48u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // the marking ends: 0x98AC30(p, 1)
            auto endMarking = [&](uint32_t site) -> Result {
                R.u64(a0, R(s1));
                R.s32(a1, 1u);
                PES6_CALL(fnEndMarking, site);
                return finish();
            };
            // run to the point (0x98C808)
            auto runToPoint = [&]() -> Result {
                PES6_CALL(fnInPlay, 0x98C808u);
                const bool inPlay = R(v0) != 0u;
                R.s32(v0, 0x00CB0000u); // footprint
                R.fbits(12, g.read<uint32_t>(kPointX));
                R.fbits(13, g.read<uint32_t>(kPointZ));
                R.u64(a0, R(s1));
                if (inPlay)
                {
                    hit(MM_Run);
                    PES6_CALL(fnRunTo, 0x98C848u);
                }
                else
                {
                    hit(MM_DeadBallMove);
                    PES6_CALL(fnMoveTo, 0x98C828u);
                }
                return finish();
            };
            // the sub-step a marking type wants (5, 7, 6, 10 for types 1..4; 0 = none), with the original's v1 (and
            // a0 = 1 in the first copy, 0x98C568)
            auto strictStepOf = [&](uint8_t type, bool firstCopy) -> uint8_t {
                if (firstCopy)
                    R.s32(v1, 2u); // footprint
                if (type == 2u)
                {
                    R.s32(v1, 7u);
                    return 7u;
                }
                R.s32(v1, 3u);
                if (type == 3u)
                {
                    R.s32(v1, 6u);
                    return 6u;
                }
                if (firstCopy)
                    R.s32(a0, 1u);
                if (type == 1u)
                {
                    R.s32(v1, 5u);
                    return 5u;
                }
                R.s32(v1, 4u);
                if (type == 4u)
                {
                    R.s32(v1, 10u);
                    return 10u;
                }
                return 0u;
            };

            // 1. channel 3 ("keep on him") is cleared unless the man is the opponents' first man and a threat
            {
                const int32_t man = int32_t(g.read<uint32_t>(p + kMan));
                R.s32(a3, uint32_t(man));
                R.u64(at, 0 < man ? 1u : 0u);
                R.u64(s0, 0);
                if (man > 0)
                {
                    R.u64(at, man < 23 ? 1u : 0u);
                    if (man < 23)
                    {
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        const uint16_t action = g.read<uint16_t>(ball + 0x84u);
                        R.s32(a0, 1u);
                        R.ze32(v1, action);
                        if (action != 1u) // not while a pass is under way
                        {
                            R.s32(v1, 255u);
                            if (man != 255)
                            {
                                R.s32(v1, 23u);
                                c->lo = uint64_t(int64_t(man / 23));
                                c->hi = uint64_t(int64_t(man % 23));
                                R.u64(a0, c->hi);
                            }
                            const uint32_t idx = R.u32(a0);
                            const uint32_t manRec = kRecords + idx * kRecordStride;
                            const uint8_t side = g.read<uint8_t>(p + kSide);
                            const uint32_t otherFirstAddr = kFirstMan + 2u * (side ^ 1u);
                            const uint8_t otherFirst = g.read<uint8_t>(otherFirstAddr);
                            R.s32(a2, idx * 576u); // footprint
                            R.s32(v1, otherFirstAddr);
                            R.ze32(a0, otherFirst);
                            R.s32(a1, manRec);
                            bool clear = true;
                            if (man == int32_t(otherFirst))
                            {
                                const uint8_t threat = g.read<uint8_t>(manRec + kThreat);
                                R.ze32(v1, threat);
                                if (threat == 0u)
                                    PES6_BACK(0x98C85Cu, 0x98C500u);
                                else
                                {
                                    hit(MM_KeepChannel);
                                    PES6_BACK(0x98C864u, 0x98C4F8u);
                                    clear = false;
                                }
                            }
                            if (clear)
                            {
                                hit(MM_ClearChannel);
                                R.u64(a0, R(s1));
                                R.s32(a1, 3u);
                                R.u64(a2, 0);
                                PES6_CALL(fnSetChannel, 0x98C508u);
                            }
                        }
                    }
                }
            }
            // 2. he became the first man to the ball (in play), or action class 26: the end
            {
                const uint8_t side = g.read<uint8_t>(p + kSide), id = g.read<uint8_t>(p + 0x00u);
                const uint8_t first = g.read<uint8_t>(kFirstMan + 2u * side);
                R.s32(a0, 2u * side); // footprint
                R.ze32(a1, id);
                R.ze32(v1, first);
                bool end = false;
                if (id == first)
                {
                    PES6_CALL(fnInPlay, 0x98C86Cu);
                    if (R(v0) != 0u)
                    {
                        hit(MM_FirstManEnd);
                        PES6_BACK(0x98C874u, 0x98C544u);
                        end = true;
                    }
                    else
                    {
                        R.ze32(a0, g.read<uint8_t>(p + kClass));
                        PES6_BACK(0x98C87Cu, 0x98C538u);
                    }
                }
                else
                    R.ze32(a0, g.read<uint8_t>(p + kClass));
                if (!end)
                {
                    const uint32_t cls = R.u32(a0);
                    R.s32(v1, 26u); // footprint
                    if (cls == 26u)
                    {
                        hit(MM_ClassEnd);
                        end = true;
                    }
                    else
                        g.write<uint16_t>(p + kClear1CE, 0);
                }
                if (end)
                    return endMarking(0x98C548u);
            }
            // 3. (re)start: sub-step 0, or not the one the marking type wants
            g.write<uint16_t>(p + kClear1D0, 0);
            {
                const uint8_t sub = g.read<uint8_t>(p + kSubStep);
                R.ze32(a2, sub);
                bool init = sub == 0u;
                if (init)
                    R.s32(s0, 1u);
                const uint8_t type = g.read<uint8_t>(p + kMarkType);
                R.ze32(a1, type);
                const uint8_t strict = strictStepOf(type, true);
                if (strict != 0u && sub != strict)
                {
                    R.s32(s0, 1u);
                    init = true;
                }
                if (init)
                {
                    hit(MM_Init);
                    g.write<uint32_t>(p + kScratch1EC, 0);
                    g.write<uint32_t>(p + kScratch1F0, 0);
                    // the keenness: 40 + marking ability / 2, at most 100
                    const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
                    const uint32_t squad = kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
                    const uint8_t ability = g.read<uint8_t>(squad + 0x6Bu);
                    R.s32(a2, team * 105u); // footprint
                    R.s32(a1, 20u);
                    R.s32(v1, kSquads + team * kSquadTeamStride);
                    R.ze32(v0, ability);
                    R.u64(a0, ability & 0x7Fu);
                    PES6_CALL(fnRescale, 0x98C8D0u);
                    const int32_t rescaled = int32_t(R.u32(v0));
                    int32_t keen = T.keenBase + rescaled / T.keenDiv;
                    R.s32(v1, uint32_t(keen)); // footprint
                    g.write<uint32_t>(p + kKeenness, uint32_t(keen));
                    R.u64(at, keen < T.keenMax + 1 ? 1u : 0u);
                    if (keen > T.keenMax)
                    {
                        hit(MM_KeenCap);
                        keen = T.keenMax;
                        R.s32(v1, uint32_t(keen));
                        g.write<uint32_t>(p + kKeenness, uint32_t(keen));
                        PES6_BACK(0x98C970u, 0x98C900u);
                    }
                    // at a throw-in: sub-step 2, nothing else this tick
                    const uint8_t restart = g.read<uint8_t>(kSetPiece);
                    R.s32(a2, 2u); // footprint
                    R.ze32(v1, restart);
                    if (restart == 2u)
                    {
                        hit(MM_InitThrowIn);
                        g.write<uint8_t>(p + kSubStep, 2u);
                        return finish();
                    }
                    R.s32(a1, 1u); // footprint
                    g.write<uint8_t>(p + kSubStep, 1u);
                    const uint8_t type2 = g.read<uint8_t>(p + kMarkType);
                    R.ze32(a0, type2);
                    const uint8_t step = strictStepOf(type2, false);
                    if (step != 0u)
                    {
                        hit(MM_InitStrict);
                        g.write<uint8_t>(p + kSubStep, step);
                        const uint32_t site = step == 7u ? 0x98C968u : step == 6u ? 0x98C960u : step == 5u ? 0x98C958u : 0x98C950u;
                        PES6_BACK(site, 0x98C5E8u);
                    }
                    else
                    {
                        hit(MM_InitLoose);
                        R.ze32(v1, g.read<uint8_t>(p + kSubStep));
                        PES6_BACK(0x98C948u, 0x98C5ECu);
                    }
                }
            }

            // 4. sub-steps 2 / 3: the throw-in / corner spot by the man while that restart lasts
            auto restartMark = [&](uint8_t n) -> Result {
                hit(n == 2u ? MM_Sub2 : MM_Sub3);
                const uint8_t restart = g.read<uint8_t>(kSetPiece);
                R.ze32(v1, restart);
                if (restart != n)
                {
                    hit(MM_RestartOver);
                    R.s32(v1, 1u);
                    g.write<uint8_t>(p + kSubStep, 1u);
                    return finish();
                }
                R.u64(a0, R(s1));
                PES6_CALL(fnRestartSpot, n == 2u ? 0x98C9F8u : 0x98CA1Cu);
                if (R(v0) != 0u)
                {
                    hit(MM_RestartSpot);
                    PES6_BACK(n == 2u ? 0x98CA00u : 0x98CA24u, 0x98C808u);
                    return runToPoint();
                }
                hit(MM_RestartEnd);
                return endMarking(n == 2u ? 0x98CA0Cu : 0x98CA30u);
            };
            // 4. the marking proper (0x98C668)
            auto markMan = [&]() -> Result {
                // tight marking: tactics mode 2/3 or a strict sub-step
                const uint8_t mode = g.read<uint8_t>(p + kMarkMode);
                R.ze32(v1, mode); // footprint
                R.s32(v0, 3u);
                R.u64(s0, 0);
                bool tight = mode == 3u;
                if (!tight)
                {
                    R.s32(v0, 2u);
                    tight = mode == 2u;
                    if (!tight)
                        R.s32(v0, 1u);
                }
                if (tight)
                    R.s32(s0, 1u);
                const uint8_t sub = g.read<uint8_t>(p + kSubStep);
                R.ze32(v1, sub);
                bool strictSub = false;
                for (uint8_t s : {7u, 10u, 5u, 6u})
                {
                    R.s32(v0, s); // footprint
                    if (sub == s)
                    {
                        strictSub = true;
                        break;
                    }
                }
                if (strictSub)
                    R.s32(s0, 1u);
                if (R(s0) != 0u)
                    hit(MM_Tight);
                const uint32_t man = g.read<uint32_t>(p + kMan);
                R.s32(v0, man);
                if (man == 0u)
                {
                    hit(MM_NoMan);
                    return endMarking(0x98C978u);
                }
                // the marking job gave him another man
                R.u64(a0, R(s1));
                PES6_CALL(fnShouldSwitch, 0x98C6F0u);
                if (R(v0) != 0u)
                {
                    hit(MM_Switch);
                    const uint8_t assigned = g.read<uint8_t>(p + kAssigned);
                    R.ze32(v1, assigned);
                    R.s32(v0, 2u); // footprint
                    g.write<uint32_t>(p + kMan, assigned);
                    const uint8_t type = g.read<uint8_t>(p + kMarkType);
                    R.ze32(v1, type);
                    if (type == 2u)
                    {
                        hit(MM_SwitchType2);
                        R.ze32(a1, g.read<uint8_t>(p + kAssigned));
                        R.u64(a0, R(s1));
                        R.u64(a2, 0);
                        PES6_CALL(fnSetMarked, 0x98C9A8u);
                        PES6_BACK(0x98C9B0u, 0x98C700u);
                        R.s32(v1, g.read<uint32_t>(p + kMan));
                    }
                    else
                    {
                        R.s32(v1, g.read<uint32_t>(p + kMan));
                        PES6_BACK(0x98C99Cu, 0x98C704u);
                    }
                }
                else
                    R.s32(v1, g.read<uint32_t>(p + kMan));
                // the man's record
                const int32_t manId = int32_t(R.u32(v1));
                R.s32(v0, 255u);
                if (manId == 255)
                    R.s32(a0, 1u);
                else
                {
                    R.s32(v0, 23u);
                    c->lo = uint64_t(int64_t(manId / 23));
                    c->hi = uint64_t(int64_t(manId % 23));
                    R.u64(a0, c->hi);
                }
                const uint32_t idx = R.u32(a0);
                const uint32_t manRec = kRecords + idx * kRecordStride;
                R.s32(v1, idx * 576u); // footprint
                R.s32(v0, kRecords);
                R.u64(a0, R(s1));
                R.s32(a1, 3u);
                R.s32(s2, manRec);
                PES6_CALL(fnChannel, 0x98C738u);
                if (R(v0) != 0u)
                    hit(MM_Channel3); // keep on him: no drop tests
                else
                {
                    // drop the man?
                    const uint8_t assigned = g.read<uint8_t>(p + kAssigned);
                    R.ze32(v0, assigned);
                    if (assigned == 0u)
                    {
                        hit(MM_Unassigned);
                        return endMarking(0x98C9B8u);
                    }
                    R.u64(a0, R(s2));
                    PES6_CALL(fnFreeToDrop, 0x98C754u);
                    if (R(v0) != 0u)
                    {
                        hit(MM_FreeToDrop);
                        return endMarking(0x98C9C8u);
                    }
                    const uint8_t threat = g.read<uint8_t>(R.u32(s2) + kThreat);
                    R.ze32(v0, threat);
                    R.s32(a1, 1u);
                    if (threat == 0u)
                    {
                        hit(MM_Harmless);
                        R.u64(a0, R(s1));
                        PES6_CALL(fnEndMarking, 0x98C784u);
                        return finish();
                    }
                    if (threat == 1u && R(s0) == 0u)
                    {
                        const uint8_t role = g.read<uint8_t>(p + kRole);
                        R.ze32(v0, role); // footprint
                        R.u64(at, role < T.dropRole ? 1u : 0u);
                        if (role < T.dropRole)
                        {
                            PES6_CALL(fnInPlay, 0x98C7ACu);
                            if (R(v0) != 0u)
                            {
                                hit(MM_LooseDrop);
                                return endMarking(0x98C7C0u);
                            }
                        }
                    }
                }
                // the spot: the defensive point, overridden by the marking spot goal-side of the man
                hit(MM_Spot);
                R.u64(a0, R(s1));
                R.u64(a1, 0);
                PES6_CALL(fnDefensivePoint, 0x98C9DCu);
                R.ze32(a1, g.read<uint8_t>(p + kMan));
                R.u64(a0, R(s1));
                PES6_CALL(fnMarkSpot, 0x98C9E8u);
                PES6_BACK(0x98C9F0u, 0x98C808u);
                return runToPoint();
            };

            // 4. by sub-step (0x98C5E8)
            const uint8_t sub = g.read<uint8_t>(p + kSubStep);
            R.ze32(v1, sub);
            R.s32(a0, 3u); // footprint
            if (sub == 3u)
                return restartMark(3u);
            R.s32(a0, 2u); // footprint
            if (sub == 2u)
                return restartMark(2u);
            for (uint8_t s : {6u, 1u, 7u})
            {
                R.s32(v0, s); // footprint
                if (sub == s)
                    return markMan();
            }
            R.s32(v0, 10u); // footprint
            if (sub != 10u)
            {
                R.s32(v0, 5u); // footprint
                if (sub != 5u)
                {
                    hit(MM_RunOnly);
                    return runToPoint();
                }
            }
            // 5 / 10 stay only for the types 1 / 4, else back to 1
            const uint8_t type = g.read<uint8_t>(p + kMarkType);
            R.ze32(v1, type);
            R.s32(v0, 4u); // footprint
            if (type != 4u)
            {
                R.s32(v0, 1u); // footprint
                if (type != 1u)
                {
                    hit(MM_StrictLapsed);
                    g.write<uint8_t>(p + kSubStep, 1u);
                }
            }
            return markMan();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiMarkingRewrites()
    {
        Rewrite r{"Pes6AiBhv_ManMark", "aibhv", 0x0098C460u, &manMark, false, 4000000, 200000, 1024, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
