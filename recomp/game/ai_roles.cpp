// The original AI's per-role adjusters of the off-ball point (docs/GAME_AI.md §7.3 point 3, §7.4 point 5), rewritten
// readable, group aipos (part of the "Classic AI, deciphered" variant PES6_REWRITE=aiclassic), all in game.ovl except
// 0x922120 (training_free).
// After the formation / off-ball point is computed (0x912D50 with the ball, 0x912530 without: the point in
// 0xCB531C x / 0xCB5320 z, 0xCB5324 = the goal direction as a float), a function chosen by the formation role +0x10
// moves it:
//   0x978910  Pes6AiRole_WideAttack      (with the ball, roles 15-16 and 22-23: the wide players)
//   0x976510  Pes6AiRole_Striker         (with the ball, roles 29-40: the forwards)
//   0x9783E0  Pes6AiRole_CentralMidfield (with the ball, roles 17-21)
//   0x975DE0  Pes6AiRole_FullBackOverlap (with the ball, roles 8-9: the full-backs)
//   0x975950  Pes6AiRole_BackLine        (with the ball, roles 0-7 and the rest: the defenders)
//   0x974B50  Pes6AiRole_DefendLine      (without the ball, roles 1-3 and 6-7)
//   0x977330  Pes6AiRole_MidfieldScreen  (without the ball, roles 17-24)
//   0x976280  Pes6AiRole_ForwardOutlet   (without the ball, role 0 and the roles from 29: the forwards)
//   0x974510  Pes6AiRole_FullBackCover   (without the ball, roles 8-9 and 15-16: full-backs and wing-backs)
// then the team's manual strategies (training_free) and the run to the point:
//   0x922120  Pes6AiRole_ManualStrategies (the 4 strategy slots: centre / flank attacks, switch, mirror, press, counter)
//   0x9842D0  Pes6AiRole_RunToPoint      (aim +0x6C/+0x70 with the player's jitter, the pitch limits, the run order)
//
// How it is written: as ai_jobs.cpp. The logic reads as the game does it; every call goes through the function table,
// every backward branch is a real checkpoint, the frame and the callee-saved registers are the original's at every
// call. The callees are small leaf functions (0x983610, 0x90B8B0, 0x288670) and the caller (0x912D50 / 0x912530) runs
// more of them, so every scratch register the original writes is mirrored ("footprint" lines, no game logic).
#include "ai_roles.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        WideAttackTuning g_wideAttack;
        StrikerTuning g_striker;
        CentralMidfieldTuning g_centralMidfield;
        FullBackTuning g_fullBack;
        BackLineTuning g_backLine;
        DefendLineTuning g_defendLine;
        MidfieldScreenTuning g_midfieldScreen;
        ForwardOutletTuning g_forwardOutlet;
        FullBackCoverTuning g_fullBackCover;
        RunToTuning g_runTo;
        StrategyTuning g_strategy;
    }
    WideAttackTuning &wideAttackTuning() { return g_wideAttack; }
    StrikerTuning &strikerTuning() { return g_striker; }
    CentralMidfieldTuning &centralMidfieldTuning() { return g_centralMidfield; }
    FullBackTuning &fullBackTuning() { return g_fullBack; }
    BackLineTuning &backLineTuning() { return g_backLine; }
    DefendLineTuning &defendLineTuning() { return g_defendLine; }
    MidfieldScreenTuning &midfieldScreenTuning() { return g_midfieldScreen; }
    ForwardOutletTuning &forwardOutletTuning() { return g_forwardOutlet; }
    FullBackCoverTuning &fullBackCoverTuning() { return g_fullBackCover; }
    RunToTuning &runToTuning() { return g_runTo; }
    StrategyTuning &strategyTuning() { return g_strategy; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kPointX = 0x00CB531Cu, kPointZ = 0x00CB5320u, kPointDir = 0x00CB5324u; // positioning output
        constexpr uint32_t kFocusZ = 0x00CB5330u;      // float[2] by side: the team's focus point z (0x9E20D0)
        constexpr uint32_t kSideBackX = 0x00591E88u;   // float[2] by side: written by 0x907230 with the lines [?]
        constexpr uint32_t kTeamLevel = 0x00591EEEu;   // u8[2] by team: the attack/defence level 0..4
        constexpr uint32_t kPredictZAhead = 0x005926E2u; // u8: ticks (frames -> ticks table)
        constexpr uint32_t kPredictXAhead = 0x005926E1u; // u8
        constexpr uint32_t kPredictAhead = 0x005926E6u;  // u8
        constexpr uint32_t kBallPtr = 0x003E7574u;     // *(gp - 32252): the ball object
        constexpr uint32_t kBallX = 0x10u, kBallZ = 0x18u, kBallPathX = 0x47Cu, kBallPathZ = 0xB7Cu; // its x, predicted x/z per tick
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kSquadAttack = 0x81u;       // & 0x7F: the attack ability
        // the player record's fields
        constexpr uint32_t kRole = 0x10u, kSlot = 0x11u, kTeam = 0x12u, kSide = 0x13u, kX = 0xE0u;

        // the functions they call
        constexpr uint32_t fnPhaseOf = 0x98ED30u;      // (id): MatchPlayer::teamPhase +0x20D
        constexpr uint32_t fnLerpTenths = 0x983610u;   // f0 = lerp(f12, f13, f14 / 10), f14 clamped to 0..10
        constexpr uint32_t fnLerpPercent = 0x9835C0u;  // f0 = lerp(f12, f13, f14 %), f14 <= 0 / >= 100 clamp
        constexpr uint32_t fnArrowClass = 0x90B8B0u;   // (p, 0): +0x1DC 0/1/7 -> 0; 3/4/5 -> 2; else 1
        constexpr uint32_t fnRescale = 0x288670u;      // (v, base): (v - base) * 100 / (100 - base), 0 at or below

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, t3 = 11, t4 = 12, s0 = 16, s1 = 17, s2 = 18, s3 = 19,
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
            void f(int r, float v) { c->f[r] = v; }
            void fbits(int r, uint32_t bits) { std::memcpy(&c->f[r], &bits, 4); } // mtc1
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
        };
        uint32_t bitsOf(float v)
        {
            uint32_t b;
            std::memcpy(&b, &v, 4);
            return b;
        }
        float fromBits(uint32_t b)
        {
            float v;
            std::memcpy(&v, &b, 4);
            return v;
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
// the same inside a helper returning bool (false: stopped, the caller returns Resumed)
#define PES6_CALL_B(target, site)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return false;                                                                                              \
    } while (0)

        // The squad's attack ability rescaled above `base` (0x288670), then z this many tenths toward the centre:
        // 0xCB5320 = lerp(z, 0, ability / div + k) (the common block: rescale call at site, lerp call at site2)
        bool tuckToCentre(Guest &g, uint32_t p, int32_t base, int32_t div, int32_t k, uint32_t site, uint32_t site2)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
            const uint32_t squad = squadOf(team, slot);
            const uint8_t raw = g.read<uint8_t>(squad + kSquadAttack);
            // footprint: the squad address as the original computes it
            R.s32(a2, team * 105u);
            R.s32(a0, kSquads);
            R.ze32(v1, slot);
            R.s32(a1, uint32_t(base));
            R.s32(v1, kSquads + team * kSquadTeamStride);
            R.ze32(v0, raw);
            R.u64(a0, raw & 0x7Fu);
            PES6_CALL_B(fnRescale, site);
            const int32_t ability = int32_t(R.u32(v0));
            const int32_t tenths = ability / div + k;
            // footprint: / 20 by the multiply
            const int64_t m = int64_t(0x66666667) * ability;
            c->lo = uint64_t(int64_t(int32_t(m)));
            c->hi = uint64_t(int64_t(int32_t(m >> 32)));
            R.s32(a0, uint32_t(ability) >> 31);
            R.u64(v1, c->hi);
            R.f(12, g.read<float>(kPointZ));
            R.fbits(13, 0u);
            R.s32(v0, uint32_t(tenths));
            R.fbits(0, uint32_t(tenths));
            R.f(14, FPU_CVT_S_W(tenths));
            PES6_CALL_B(fnLerpTenths, site2);
            R.s32(v1, 0x00CB0000u); // footprint
            g.write<float>(kPointZ, c->f[0]);
            return true;
        }

        // ---- blocks shared by 0x978910 and 0x9783E0 (the same code at other addresses; Tn = their tuning)
        // x += dir x level x step (adda.s 0 + x, madd.s dir x step); levelInA1: the original loads the level into a1
        // (arrow classes 0/1) or a0 (class 2)
        void levelForward(Guest &g, uint32_t p, float dir, int32_t step, bool levelInA1)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint8_t team = g.read<uint8_t>(p + kTeam), level = g.read<uint8_t>(kTeamLevel + team);
            const float x = g.read<float>(kPointX);
            const int32_t ahead = int32_t(level) * step;
            // footprint
            R.s32(a0, 0x00CB0000u);
            R.s32(a1, kTeamLevel);
            R.ze32(a2, team);
            R.f(1, x);
            R.fbits(0, 0u);
            R.f(2, dir);
            R.s32(a0, kTeamLevel + team);
            if (levelInA1)
                R.ze32(a1, level);
            R.ze32(a0, level);
            FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
            R.s32(v1, 0x00CB0000u);
            R.s32(a0, uint32_t(ahead));
            R.fbits(0, uint32_t(ahead));
            c->f[0] = FPU_CVT_S_W(ahead);
            c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[0]));
            g.write<float>(kPointX, c->f[0]);
        }
        // Forward by the level and the arrow class (0x90B8B0 at siteArrow; a0 = the player already): class 2 first
        // pulls x midBallXTenths toward the ball's predicted x (0x983610 at siteLerp). arrowOut = the class.
        template <class Tn>
        bool advanceByArrow(Guest &g, const Tn &T, uint32_t p, float dir, uint32_t siteArrow, uint32_t siteLerp,
                            uint32_t &arrowOut)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            R.u64(a1, 0);
            PES6_CALL_B(fnArrowClass, siteArrow);
            const uint32_t arrow = uint32_t(R(v0) & 0xFFu);
            arrowOut = arrow;
            R.u64(a0, arrow);
            R.s32(v1, 2u);
            if (arrow != 2u)
            {
                levelForward(g, p, dir, T.levelStep[arrow == 0u ? 0 : 1], true);
                return true;
            }
            const uint32_t ball = g.read<uint32_t>(kBallPtr);
            const uint8_t ahead = g.read<uint8_t>(kPredictXAhead);
            // footprint
            R.s32(v0, 0x00590000u);
            R.s32(a0, ball);
            R.ze32(v1, ahead);
            R.s32(v0, bitsOf(T.midBallXTenths));
            R.fbits(14, bitsOf(T.midBallXTenths));
            R.s32(v0, 0x00CB0000u);
            R.f(12, g.read<float>(kPointX));
            R.s32(v0, uint32_t(ahead) << 2);
            R.s32(v0, ball + (uint32_t(ahead) << 2));
            R.f(13, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathX));
            PES6_CALL_B(fnLerpTenths, siteLerp);
            R.s32(v1, 0x00CB0000u); // footprint
            R.s32(a1, 0x00590000u);
            g.write<float>(kPointX, c->f[0]);
            levelForward(g, p, dir, T.levelStep[2], false);
            return true;
        }
        // The overlap depth: x = dir x (overlapDepth - (overlapLevels - level) x overlapStep) below overlapFullLevel;
        // returns true at or above it, where the caller writes dir x overlapDepth (fullDepth) and branches back
        template <class Tn>
        bool overlapDepth(Guest &g, const Tn &T, uint32_t p, float dir)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint8_t team = g.read<uint8_t>(p + kTeam), level = g.read<uint8_t>(kTeamLevel + team);
            // footprint
            R.ze32(a0, team);
            R.s32(v1, kTeamLevel + team);
            R.ze32(a1, level);
            R.u64(at, level < T.overlapFullLevel ? 1u : 0u);
            if (level >= T.overlapFullLevel)
                return true;
            const int32_t shorter = (T.overlapLevels - int32_t(level)) * T.overlapStep;
            // footprint
            R.s32(a0, uint32_t(T.overlapLevels - int32_t(level)));
            R.s32(v1, 0x46260000u);
            R.u64(a1, bitsOf(T.overlapDepth));
            R.s32(v1, uint32_t(shorter));
            R.fbits(1, uint32_t(shorter));
            R.s32(a0, 0x00CB0000u);
            R.f(0, T.overlapDepth);
            c->f[1] = FPU_CVT_S_W(shorter);
            R.s32(v1, 0x00CB0000u);
            c->f[1] = FPU_SUB_S(c->f[0], c->f[1]);
            R.f(0, dir);
            c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
            g.write<float>(kPointX, c->f[0]);
            return false;
        }
        template <class Tn>
        void fullDepth(Guest &g, const Tn &T, float dir)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            R.s32(a0, 0x00CB0000u);
            R.s32(v1, 0x46260000u);
            R.f(0, dir);
            R.u64(a1, bitsOf(T.overlapDepth));
            R.fbits(1, bitsOf(T.overlapDepth));
            R.s32(v1, 0x00CB0000u);
            c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
            g.write<float>(kPointX, c->f[0]);
        }
        // |x| (truncated to whole units) at most maxDepth. Returns 0 within, -1 / +1 the side clamped
        int clampDepth(Guest &g, float maxDepth)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            R.s32(v1, 0x00CB0000u);
            const float x = g.read<float>(kPointX);
            R.f(2, x);
            const int32_t whole = FPU_CVT_W_S(x);
            R.fbits(0, uint32_t(whole));
            R.s32(v1, uint32_t(whole));
            if (whole <= 0)
                R.s32(v1, 0u - uint32_t(whole));
            const int32_t mag = int32_t(R.u32(v1));
            R.fbits(0, uint32_t(mag));
            c->f[1] = FPU_CVT_S_W(mag);
            R.s32(v1, 0x46260000u);
            R.u64(v1, bitsOf(maxDepth));
            R.fbits(0, bitsOf(maxDepth));
            const bool within = FPU_C_OLE_S(c->f[1], c->f[0]);
            R.fcc(within);
            if (within)
                return 0;
            R.fbits(0, 0u);
            const bool neg = FPU_C_OLT_S(c->f[2], c->f[0]);
            R.fcc(neg);
            const int32_t sign = neg ? -1 : 1;
            R.s32(v1, uint32_t(sign));
            R.fbits(0, uint32_t(sign));
            R.s32(a0, 0x40000000u);
            c->f[2] = FPU_CVT_S_W(sign);
            const float twice = FPU_ADD_S(maxDepth, maxDepth); // 21298
            R.s32(v1, 0x46A60000u);
            R.u64(a1, bitsOf(twice));
            R.s32(v1, 0x00CB0000u);
            R.fbits(1, bitsOf(twice));
            R.fbits(0, 0x40000000u); // 2
            c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
            c->f[0] = g.fdiv(c->f[1], c->f[0]);
            g.write<float>(kPointX, c->f[0]);
            return sign;
        }
        // Phase 5 (the ball deep and central): x deepBallXTenths toward the ball (0x983610 at site); a player not yet
        // past deepHoldX holds at dir x deepHold (holdOut); z toward the centre (tuckToCentre at sites 2 and 3)
        template <class Tn>
        bool deepPhase(Guest &g, const Tn &T, uint32_t p, float dir, uint32_t site, uint32_t site2, uint32_t site3,
                       bool &holdOut)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t ball = g.read<uint32_t>(kBallPtr);
            R.s32(v1, ball);
            R.s32(v0, bitsOf(T.deepBallXTenths));
            R.fbits(14, bitsOf(T.deepBallXTenths));
            R.s32(v0, 0x00CB0000u);
            R.f(13, g.read<float>(ball + kBallX));
            R.f(12, g.read<float>(kPointX));
            PES6_CALL_B(fnLerpTenths, site);
            R.s32(v0, 0x00CB0000u);
            g.write<float>(kPointX, c->f[0]);
            R.f(0, g.read<float>(p + kX));
            c->f[1] = FPU_ABS_S(c->f[0]);
            R.s32(v0, 0x46100000u);
            R.u64(v0, bitsOf(T.deepHoldX));
            R.fbits(0, bitsOf(T.deepHoldX));
            const bool notPast = FPU_C_OLT_S(c->f[1], c->f[0]);
            R.fcc(notPast);
            holdOut = notPast;
            if (notPast)
            {
                R.s32(v1, 0x00CB0000u);
                R.s32(v0, 0x45C00000u);
                R.f(0, dir);
                R.u64(a0, bitsOf(T.deepHold));
                R.fbits(1, bitsOf(T.deepHold));
                R.s32(v0, 0x00CB0000u);
                c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                g.write<float>(kPointX, c->f[0]);
            }
            return tuckToCentre(g, p, T.tuckAbilityBase, T.tuckAbilityDiv, T.deepTuckBase, site2, site3);
        }

        // =============================================================================================================
        // 0x978910 Pes6AiRole_WideAttack (a0 = the player of the team with the ball; roles 15-16, 22-23)
        //   By his team phase:
        //   0/1 (the ball around halfway): x = 0x591E88[side] / 2;
        //   2/3 (the attacking half): z 1/10 toward the ball's predicted z; then forward by level x 192 (no arrow),
        //       x 384 (other arrows) or, for the forward arrows (class 2), x 1/10 toward the ball's predicted x and
        //       level x 512 forward;
        //   4 (the ball wide and deep): the forward arrows go up to 10649 (46 m from halfway, the byline area) at
        //       level >= 3, 1024 shorter per level below 4 under it (the overlap); the winger on the far side of the
        //       focus (role 23 or 22 by the side of focus z) tucks in toward the centre by (attack / 20 + 1) tenths;
        //       |x| at most 10649;
        //   5 (the ball deep and central): x 1/10 toward the ball, but a player not yet past 9241 holds at 6169; z
        //       toward the centre by (attack / 20 + 3) tenths (he comes in for the cross).
        //   Phases >= 6 (none): unchanged.
        constexpr uint32_t kWidePhaseTable = 0x00CAA0B0u; // game.ovl data: u32[6] by phase -> the case label
        constexpr uint32_t kWideHalfway = 0x978954u, kWideMid = 0x97898Cu, kWideWide = 0x978B14u, kWideDeep = 0x978DC0u;
        enum WidePath : int
        {
            W_PhaseOut, W_Halfway, W_MidNone, W_MidOther, W_MidForward, W_WideNoArrow, W_WideLowLevel, W_WideFullLevel,
            W_FocusNeg, W_FocusPos, W_Tuck, W_NoTuck, W_InDepth, W_ClampNeg, W_ClampPos, W_Deep, W_DeepHold,
            W_DeepIn, W_Count
        };
        const char *const kWideNames[W_Count] = {"phaseOut", "halfway", "midNone", "midOther", "midForward",
                                                 "wideNoArrow", "wideLowLevel", "wideFullLevel", "focusNeg", "focusPos",
                                                 "tuck", "noTuck", "inDepth", "clampNeg", "clampPos", "deep",
                                                 "deepHold", "deepIn"};
        uint64_t g_wideHits[W_Count];
        const Coverage g_wideCov{"0x978910 Pes6AiRole_WideAttack", kWideNames, g_wideHits, W_Count};
        Result wideAttack(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::WideAttackTuning &T = ai::wideAttackTuning();
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 6u; ++i) // (a phase target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kWidePhaseTable + 4u * i);
                if (label != kWideHalfway && label != kWideMid && label != kWideWide && label != kWideDeep)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_wideHits[path]; };
            // footprint: the prologue (frame of 32: ra, s0 as a quadword)
            R.s32(spr, sp);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            auto finish = [&]() -> Result { // 0x978EE8
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x00978EF0u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);

            R.ze32(a0, g.read<uint8_t>(p + 0x00u));
            PES6_CALL(fnPhaseOf, 0x978920u);
            const uint32_t phase = uint32_t(R(v0) & 0xFFu);
            R.u64(v1, phase);
            R.u64(at, phase < 6u ? 1u : 0u);
            if (phase >= 6u)
            {
                hit(W_PhaseOut);
                return finish();
            }
            const uint32_t label = g.read<uint32_t>(kWidePhaseTable + 4u * phase);
            // footprint: the jump table
            R.s32(a0, kWidePhaseTable);
            R.s32(v1, kWidePhaseTable + 4u * phase);
            R.s32(v1, label);

            if (label == kWideHalfway)
            {
                // ---- phases 0/1: halfway to 0x591E88[side]
                hit(W_Halfway);
                const uint8_t side = g.read<uint8_t>(p + kSide);
                R.ze32(a2, side);
                R.s32(a0, bitsOf(T.halfwayDiv));
                R.fbits(1, bitsOf(T.halfwayDiv));
                R.s32(a1, 0x00591E00u);
                R.s32(v1, 0x00CB0000u);
                R.s32(a0, 0x00591E00u + 4u * side);
                R.f(0, g.read<float>(kSideBackX + 4u * side));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                g.write<float>(kPointX, c->f[0]);
                return finish();
            }
            if (label == kWideMid)
            {
                // ---- phases 2/3: z toward the ball's predicted z, then forward by the level and the arrow
                {
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint8_t ahead = g.read<uint8_t>(kPredictZAhead);
                    // footprint
                    R.s32(v0, 0x00590000u);
                    R.s32(a0, ball);
                    R.ze32(v1, ahead);
                    R.s32(v0, bitsOf(T.midBallZTenths));
                    R.fbits(14, bitsOf(T.midBallZTenths));
                    R.s32(v0, 0x00CB0000u);
                    R.f(12, g.read<float>(kPointZ));
                    R.s32(v0, uint32_t(ahead) << 2);
                    R.s32(v0, ball + (uint32_t(ahead) << 2));
                    R.f(13, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathZ));
                    PES6_CALL(fnLerpTenths, 0x9789B0u);
                    R.s32(v0, 0x00CB0000u);
                    R.u64(a0, R(s0));
                    g.write<float>(kPointZ, c->f[0]);
                }
                uint32_t arrow = 0;
                if (!advanceByArrow(g, T, p, dir, 0x9789C4u, 0x978AB8u, arrow))
                    return Result::Resumed;
                hit(arrow == 2u ? W_MidForward : arrow == 0u ? W_MidNone : W_MidOther);
                return finish();
            }
            if (label == kWideWide)
            {
                // ---- phase 4: the overlap, the far winger tucks in, the depth limit
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(fnArrowClass, 0x978B18u);
                const uint32_t arrow = uint32_t(R(v0) & 0xFFu);
                R.u64(a0, arrow);
                R.s32(v1, 2u);
                if (arrow == 2u)
                {
                    if (!overlapDepth(g, T, p, dir))
                        hit(W_WideLowLevel);
                    else
                    {
                        hit(W_WideFullLevel); // (0x978EC4, then back to 0x978B94)
                        fullDepth(g, T, dir);
                        PES6_BACK(0x978EE0u, 0x978B94u);
                    }
                }
                else
                    hit(W_WideNoArrow);
                // 0x978B94: which winger is on the far side of the focus
                {
                    const uint8_t side = g.read<uint8_t>(p + kSide);
                    const float focusZ = g.read<float>(kFocusZ + 4u * side);
                    // footprint
                    R.s32(v1, 0x00CB0000u);
                    R.ze32(a1, side);
                    R.f(1, dir);
                    R.s32(a0, kFocusZ);
                    R.fbits(0, 0u);
                    R.s32(v1, 4u * side);
                    R.s32(v1, kFocusZ + 4u * side);
                    R.f(2, focusZ);
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    const bool focusNeg = FPU_C_OLT_S(c->f[1], c->f[0]);
                    R.fcc(focusNeg);
                    hit(focusNeg ? W_FocusNeg : W_FocusPos);
                    const uint8_t role = g.read<uint8_t>(p + kRole);
                    const uint8_t tuckRole = focusNeg ? T.tuckRoleFocusNeg : T.tuckRoleFocusPos;
                    R.ze32(a0, role);
                    R.s32(v1, tuckRole);
                    if (role == tuckRole)
                    {
                        hit(W_Tuck);
                        if (!tuckToCentre(g, p, T.tuckAbilityBase, T.tuckAbilityDiv, T.tuckBase,
                                          focusNeg ? 0x978C20u : 0x978CC8u, focusNeg ? 0x978C5Cu : 0x978D04u))
                            return Result::Resumed;
                    }
                    else
                        hit(W_NoTuck);
                }
                // 0x978D14: |x| at most maxDepth
                const int clamped = clampDepth(g, T.maxDepth);
                hit(clamped == 0 ? W_InDepth : clamped < 0 ? W_ClampNeg : W_ClampPos);
                return finish();
            }
            // ---- phase 5 (kWideDeep): toward the ball, hold short of the box, come in for the cross
            hit(W_Deep);
            bool hold = false;
            if (!deepPhase(g, T, p, dir, 0x978DD4u, 0x978E70u, 0x978EACu, hold))
                return Result::Resumed;
            hit(hold ? W_DeepHold : W_DeepIn);
            return finish();
        }

        // =============================================================================================================
        // 0x9783E0 Pes6AiRole_CentralMidfield (a0 = the player of the team with the ball; roles 17-21)
        //   The same code as 0x978910 with other tunings. By his team phase:
        //   0/1: x halfway between it and 0x591E88[side]; z toward the ball's predicted z by |z - ball z| / 512
        //        percent (the farther across, the faster he shifts with the ball);
        //   2/3: the same z shift, then forward by the level and the arrow (192 / 384 / 1/10 toward the ball and 512);
        //   4: any arrow (class 1 or 2) goes up to the overlap depth (10649, 1024 shorter per level below 4 under
        //      level 3); |x| at most 10649;
        //   5: as 0x978910's phase 5 (toward the ball, hold at 6169 short of 9241, z toward the centre).
        constexpr uint32_t kMidPhaseTable = 0x00CAA090u; // game.ovl data: u32[6] by phase -> the case label
        constexpr uint32_t kCmHalfway = 0x978424u, kCmMid = 0x9784D0u, kCmWide = 0x978694u, kCmDeep = 0x9787CCu;
        enum MidfieldPath : int
        {
            M_PhaseOut, M_Halfway, M_MidNone, M_MidOther, M_MidForward, M_WideNoArrow, M_WideLowLevel,
            M_WideFullLevel, M_InDepth, M_ClampNeg, M_ClampPos, M_Deep, M_DeepHold, M_DeepIn, M_Count
        };
        const char *const kMidfieldNames[M_Count] = {"phaseOut", "halfway", "midNone", "midOther", "midForward",
                                                     "wideNoArrow", "wideLowLevel", "wideFullLevel", "inDepth",
                                                     "clampNeg", "clampPos", "deep", "deepHold", "deepIn"};
        uint64_t g_midfieldHits[M_Count];
        const Coverage g_midfieldCov{"0x9783E0 Pes6AiRole_CentralMidfield", kMidfieldNames, g_midfieldHits, M_Count};
        Result centralMidfield(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::CentralMidfieldTuning &T = ai::centralMidfieldTuning();
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 6u; ++i) // (a phase target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kMidPhaseTable + 4u * i);
                if (label != kCmHalfway && label != kCmMid && label != kCmWide && label != kCmDeep)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_midfieldHits[path]; };
            // footprint: the prologue (frame of 32: ra, s0 as a quadword)
            R.s32(spr, sp);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            auto finish = [&]() -> Result { // 0x9788F4
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x009788FCu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            // z = lerp(z, the ball's predicted z, |z - ball z| / zShiftUnit percent) (0x9835C0 at site); a0 = the ball
            auto shiftWithBall = [&](uint32_t ball, uint32_t site) -> bool {
                R.f(0, g.read<float>(ball + kBallZ));
                c->f[0] = FPU_SUB_S(c->f[12], c->f[0]);
                const int32_t whole = FPU_CVT_W_S(c->f[0]);
                R.fbits(0, uint32_t(whole));
                R.s32(v1, uint32_t(whole));
                if (whole <= 0)
                    R.s32(v1, 0u - uint32_t(whole));
                const int32_t mag = int32_t(R.u32(v1));
                int32_t percent = mag / T.zShiftUnit; // (sra 9, rounded toward zero as the original)
                R.s32(v0, uint32_t(mag >> 9));
                if (mag < 0)
                    R.s32(v0, uint32_t((mag + 511) >> 9));
                R.fbits(0, uint32_t(percent));
                const uint8_t ahead = g.read<uint8_t>(kPredictZAhead);
                R.s32(v0, 0x00590000u);
                R.ze32(v0, ahead);
                R.s32(v0, uint32_t(ahead) << 2);
                R.s32(v0, ball + (uint32_t(ahead) << 2));
                R.f(13, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathZ));
                c->f[14] = FPU_CVT_S_W(percent);
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpPercent, site);
            };

            R.ze32(a0, g.read<uint8_t>(p + 0x00u));
            PES6_CALL(fnPhaseOf, 0x9783F0u);
            const uint32_t phase = uint32_t(R(v0) & 0xFFu);
            R.u64(v1, phase);
            R.u64(at, phase < 6u ? 1u : 0u);
            if (phase >= 6u)
            {
                hit(M_PhaseOut);
                return finish();
            }
            const uint32_t label = g.read<uint32_t>(kMidPhaseTable + 4u * phase);
            // footprint: the jump table
            R.s32(a0, kMidPhaseTable);
            R.s32(v1, kMidPhaseTable + 4u * phase);
            R.s32(v1, label);

            if (label == kCmHalfway)
            {
                // ---- phases 0/1: x halfway to 0x591E88[side], z with the ball
                hit(M_Halfway);
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(v0, 0x00CB0000u);
                R.s32(a1, 0x00590000u);
                R.f(1, g.read<float>(kPointX));
                R.s32(a0, bitsOf(T.halfwayDiv));
                R.fbits(0, bitsOf(T.halfwayDiv));
                R.ze32(a2, side);
                R.s32(a1, kSideBackX);
                R.s32(v1, 0x00CB0000u);
                R.s32(a0, ball);
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointZ));
                R.s32(v0, uint32_t(side) << 2);
                R.s32(v0, kSideBackX + 4u * side);
                R.f(2, g.read<float>(kSideBackX + 4u * side));
                c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                g.write<float>(kPointX, c->f[0]);
                if (!shiftWithBall(ball, 0x9784BCu))
                    return Result::Resumed;
                R.s32(v1, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                return finish();
            }
            if (label == kCmMid)
            {
                // ---- phases 2/3: z with the ball, then forward by the level and the arrow
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(a0, ball);
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointZ));
                if (!shiftWithBall(ball, 0x978530u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                R.u64(a0, R(s0));
                g.write<float>(kPointZ, c->f[0]);
                uint32_t arrow = 0;
                if (!advanceByArrow(g, T, p, dir, 0x978544u, 0x978638u, arrow))
                    return Result::Resumed;
                hit(arrow == 2u ? M_MidForward : arrow == 0u ? M_MidNone : M_MidOther);
                return finish();
            }
            if (label == kCmWide)
            {
                // ---- phase 4: any arrow goes up to the overlap depth; the depth limit
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(fnArrowClass, 0x978698u);
                const uint32_t arrow = uint32_t(R(v0) & 0xFFu);
                R.u64(a0, arrow);
                R.s32(v1, 2u);
                if (arrow != 2u)
                    R.s32(v1, 1u);
                if (arrow != 0u)
                {
                    if (!overlapDepth(g, T, p, dir))
                        hit(M_WideLowLevel);
                    else
                    {
                        hit(M_WideFullLevel); // (0x9788D0, then back to 0x978720)
                        fullDepth(g, T, dir);
                        PES6_BACK(0x9788ECu, 0x978720u);
                    }
                }
                else
                    hit(M_WideNoArrow);
                const int clamped = clampDepth(g, T.maxDepth);
                hit(clamped == 0 ? M_InDepth : clamped < 0 ? M_ClampNeg : M_ClampPos);
                return finish();
            }
            // ---- phase 5 (kCmDeep)
            hit(M_Deep);
            bool hold = false;
            if (!deepPhase(g, T, p, dir, 0x9787E0u, 0x97887Cu, 0x9788B8u, hold))
                return Result::Resumed;
            hit(hold ? M_DeepHold : M_DeepIn);
            return finish();
        }

        // =============================================================================================================
        // 0x976510 Pes6AiRole_Striker (a0 = the player of the team with the ball; roles 29-40)
        //   k = 0 / 3 / 6 by his arrow class (none / other / forward). The phase: his team phase, but phase 0 counts as
        //   3 when the ball is in his attacking zone (0x98F4A0). By phase:
        //   0/1: roles 29/30 x 2/10 toward 0x591E88[side], the others z x 6/7; within 2560 + 160 k of the ball (x)
        //        he goes that far ahead of it;
        //   2/3/5: roles 29/30 (phase 2 only) x 1/10 toward 0x591E88[side]; z away from the ball's predicted z by
        //        15 + 2k % (phase 2) / 5 + 2k % (3/5); x 2/10 toward 9241 (the edge of the box); z x 5/6 when he is
        //        central (|z| < 5160), else x 3/4; then phase 2: within 2560 + 128 k of the ball x = ball x + x + dir
        //        x that (sic); 3/5: within 2048 + 128 k x = ball x + dir x that; a focus within 3072 of his z with
        //        0x952420 (the cone test) true keeps z = his z;
        //   4 (the ball wide and deep): x 3/10 toward the ball's predicted x, then k/10 toward 12057 (the goal area
        //        line); on the focus' side z 10 % toward the other side of the ball, z halved, his own z when he is
        //        on the far side and nearer the focus; |z| at most 2344 (the goal area): he attacks the cross.
        constexpr uint32_t kStrikerPhaseTable = 0x00CA9FD0u; // game.ovl data: u32[6] by phase -> the case label
        constexpr uint32_t kStrHalfway = 0x9765CCu, kStrMid = 0x97667Cu, kStrDeep = 0x9767FCu, kStrBox = 0x9769A4u;
        constexpr uint32_t fnBallInAttackZone = 0x98F4A0u; // (p): the ball (as p's team sees it) past +-3008 ahead
        constexpr uint32_t fnConeTest = 0x952420u;      // (p, dir, width, range): != 0 = opponents in that cone [I]
        constexpr uint32_t kZ = 0xE8u;
        enum StrikerPath : int
        {
            S_ArrowNone, S_ArrowOther, S_ArrowForward, S_InZone, S_InZonePhase0, S_PhaseOut, S_Halfway, S_TargetMan,
            S_HalfwayZ, S_LeadAhead, S_Mid, S_TargetManMid, S_Deep, S_Central, S_Wide, S_MidLead, S_DeepLead, S_LaneNear,
            S_KeepLane, S_Box, S_BoxFocusSide, S_BoxFarSide, S_BoxOwnZ, S_BoxClamp, S_Count
        };
        const char *const kStrikerNames[S_Count] = {
            "arrowNone", "arrowOther", "arrowForward", "inZone", "inZonePhase0", "phaseOut", "halfway", "targetMan",
            "halfwayZ", "leadAhead", "mid", "targetManMid", "deep", "central", "wide", "midLead", "deepLead", "laneNear",
            "keepLane", "box", "boxFocusSide", "boxFarSide", "boxOwnZ", "boxClamp"};
        uint64_t g_strikerHits[S_Count];
        const Coverage g_strikerCov{"0x976510 Pes6AiRole_Striker", kStrikerNames, g_strikerHits, S_Count};
        Result striker(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::StrikerTuning &T = ai::strikerTuning();
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 6u; ++i) // (a phase target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kStrikerPhaseTable + 4u * i);
                if (label != kStrHalfway && label != kStrMid && label != kStrDeep && label != kStrBox)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_strikerHits[path]; };
            // footprint: the prologue (frame of 48: ra, s1, s0 as quadwords)
            R.s32(spr, sp);
            R.u64(a1, 0);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            R.u64(s1, R(a0));
            g.write128(sp + 0, g.reg128(s0));
            auto finish = [&]() -> Result { // 0x976C8C
                R.u64(ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 48u);
                c->branch_pc = 0x00976C98u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            const uint8_t side = g.read<uint8_t>(p + kSide);
            // z = z x num / den
            auto scaleZ = [&](float num, float den) {
                R.s32(v1, 0x00CB0000u);
                R.s32(a0, bitsOf(num));
                R.f(1, g.read<float>(kPointZ));
                R.fbits(2, bitsOf(num));
                R.s32(a0, bitsOf(den));
                R.fbits(0, bitsOf(den));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                R.s32(v1, 0x00CB0000u);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                g.write<float>(kPointZ, c->f[0]);
            };

            // ---- k by the arrow class
            PES6_CALL(fnArrowClass, 0x976524u);
            {
                const uint32_t arrow = uint32_t(R(v0) & 0xFFu);
                R.u64(v1, arrow);
                R.s32(v0, 2u);
                hit(arrow == 2u ? S_ArrowForward : arrow == 0u ? S_ArrowNone : S_ArrowOther);
                R.u64(s0, uint64_t(int64_t(T.arrowWeight[arrow == 2u ? 2 : arrow == 0u ? 0 : 1])));
            }
            const uint32_t k = R.u32(s0) & 0xFFu;
            // ---- the phase
            R.u64(a0, R(s1));
            PES6_CALL(fnBallInAttackZone, 0x976568u);
            if (R(v0) == 0u)
            {
                R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                PES6_CALL(fnPhaseOf, 0x976594u);
                R.u64(v1, R(v0) & 0xFFu);
            }
            else
            {
                hit(S_InZone);
                R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                PES6_CALL(fnPhaseOf, 0x976578u);
                R.u64(v1, R(v0) & 0xFFu);
                if (R(v1) != 0u)
                {
                    R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                    PES6_CALL(fnPhaseOf, 0x976BB4u);
                    R.u64(v1, R(v0) & 0xFFu);
                    PES6_BACK(0x976BBCu, 0x9765A0u);
                }
                else
                {
                    hit(S_InZonePhase0);
                    R.u64(v1, 3u);
                }
            }
            const uint32_t phase = uint32_t(R(v1) & 0xFFu);
            R.u64(v1, phase);
            R.u64(at, phase < 6u ? 1u : 0u);
            if (phase >= 6u)
            {
                hit(S_PhaseOut);
                return finish();
            }
            const uint32_t label = g.read<uint32_t>(kStrikerPhaseTable + 4u * phase);
            // footprint: the jump table
            R.s32(a0, kStrikerPhaseTable);
            R.s32(v1, kStrikerPhaseTable + 4u * phase);
            R.s32(v1, label);
            const uint8_t role = g.read<uint8_t>(p + kRole);
            const bool targetMan = role >= T.targetManRoleLo && role <= T.targetManRoleHi;
            // x = lerp(x, 0x591E88[side], tenths / 10) (the target men)
            auto towardBack = [&](float tenths, int vReg) {
                R.s32(vReg, 0x00CB0000u);
                R.s32(a0, 0x00590000u);
                R.ze32(a1, side);
                R.f(12, g.read<float>(kPointX));
                R.s32(vReg == v0 ? v1 : v0, bitsOf(tenths));
                R.s32(a0, kSideBackX);
                R.fbits(14, bitsOf(tenths));
                R.s32(vReg, uint32_t(side) << 2);
                R.s32(vReg, kSideBackX + 4u * side);
                R.f(13, g.read<float>(kSideBackX + 4u * side));
            };

            if (label == kStrHalfway)
            {
                // ---- phases 0/1
                hit(S_Halfway);
                R.ze32(a0, role);
                R.s32(v1, 30u); // footprint (the two role compares)
                if (role != 30u)
                    R.s32(v1, 29u);
                if (targetMan)
                {
                    hit(S_TargetMan);
                    towardBack(T.targetManTenths[0], v0);
                    PES6_CALL(fnLerpTenths, 0x976BE8u);
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x976BF4u, 0x976614u);
                }
                else
                {
                    hit(S_HalfwayZ);
                    scaleZ(T.halfwayZScale[0], T.halfwayZScale[1]);
                }
                // 0x976614: within the lead of the ball, go that far ahead of it
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(a0, ball);
                R.s32(v1, 0x00CB0000u);
                R.f(0, g.read<float>(kPointX));
                R.f(3, g.read<float>(ball + kBallX));
                c->f[0] = FPU_SUB_S(c->f[3], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.u64(a0, R(s0) & 0xFFu);
                const int32_t lead = int32_t(k) * T.halfwayLeadPerK + T.leadBase;
                R.s32(v1, k * 5u);
                R.s32(v1, uint32_t(lead));
                R.fbits(0, uint32_t(lead));
                c->f[2] = FPU_CVT_S_W(lead);
                const bool near = FPU_C_OLT_S(c->f[1], c->f[2]);
                R.fcc(near);
                if (near)
                {
                    hit(S_LeadAhead);
                    R.s32(a0, 0x00CB0000u);
                    R.s32(v1, 0x00CB0000u);
                    R.f(1, dir);
                    R.fbits(0, 0u);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[3]));
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[2]));
                    g.write<float>(kPointX, c->f[0]);
                }
                return finish();
            }
            if (label == kStrMid || label == kStrDeep)
            {
                // ---- phases 2/3/5
                const bool mid = label == kStrMid;
                hit(mid ? S_Mid : S_Deep);
                if (mid)
                {
                    R.ze32(v1, role);
                    R.s32(v0, 30u); // footprint (the two role compares)
                    if (role != 30u)
                        R.s32(v0, 29u);
                    if (targetMan)
                    {
                        hit(S_TargetManMid);
                        towardBack(T.targetManTenths[1], v0);
                        PES6_CALL(fnLerpTenths, 0x976C20u);
                        R.s32(v0, 0x00CB0000u);
                        g.write<float>(kPointX, c->f[0]);
                        PES6_BACK(0x976C2Cu, 0x976698u);
                    }
                }
                // z away from the ball's predicted z
                {
                    R.u64(s0, R(s0) & 0xFFu);
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint8_t ahead = g.read<uint8_t>(kPredictZAhead);
                    const int32_t percent = T.awayPerK * int32_t(k) + T.awayBase[mid ? 0 : 1];
                    R.s32(v0, 0x00590000u);
                    R.s32(v1, k << 1);
                    R.s32(a0, ball);
                    R.s32(a1, uint32_t(percent));
                    R.ze32(v1, ahead);
                    R.fbits(0, uint32_t(percent));
                    c->f[14] = FPU_CVT_S_W(percent);
                    R.s32(v0, 0x00CB0000u);
                    R.f(12, g.read<float>(kPointZ));
                    R.s32(v0, uint32_t(ahead) << 2);
                    R.s32(v0, ball + (uint32_t(ahead) << 2));
                    R.f(0, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathZ));
                    c->f[13] = FPU_NEG_S(c->f[0]);
                    PES6_CALL(fnLerpPercent, mid ? 0x9766D0u : 0x976834u);
                }
                // x toward the edge of the box
                R.s32(v0, 0x00CB0000u);
                R.s32(v1, 0x46100000u);
                g.write<float>(kPointZ, c->f[0]);
                R.u64(v0, bitsOf(T.depthTarget));
                R.fbits(1, bitsOf(T.depthTarget));
                R.s32(v0, 0x00CB0000u);
                R.f(0, dir);
                R.s32(v0, bitsOf(T.depthTenths));
                R.fbits(14, bitsOf(T.depthTenths));
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointX));
                c->f[13] = FPU_MUL_S(c->f[1], c->f[0]);
                PES6_CALL(fnLerpTenths, mid ? 0x976704u : 0x976868u);
                R.s32(v1, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
                // narrower when he is central
                R.f(0, g.read<float>(p + kZ));
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.s32(v1, 0x45A10000u);
                R.u64(v1, bitsOf(T.centralWidth));
                R.fbits(0, bitsOf(T.centralWidth));
                const bool central = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(central);
                hit(central ? S_Central : S_Wide);
                if (central)
                    scaleZ(T.centralZScale[0], T.centralZScale[1]);
                else
                    scaleZ(T.wideZScale[0], T.wideZScale[1]);
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                if (mid)
                {
                    // 0x97679C: within the lead, x = ball x + x + dir x lead
                    R.s32(a0, ball);
                    R.s32(v1, 0x00CB0000u);
                    R.f(2, g.read<float>(kPointX));
                    R.f(1, g.read<float>(ball + kBallX));
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[2]);
                    c->f[4] = FPU_ABS_S(c->f[0]);
                    const int32_t lead = int32_t(k) * T.leadPerK + T.leadBase;
                    R.s32(v1, k << 7);
                    R.s32(v1, uint32_t(lead));
                    R.fbits(0, uint32_t(lead));
                    c->f[3] = FPU_CVT_S_W(lead);
                    const bool near = FPU_C_OLT_S(c->f[4], c->f[3]);
                    R.fcc(near);
                    if (near)
                    {
                        hit(S_MidLead);
                        c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                        R.s32(a0, 0x00CB0000u);
                        R.s32(v1, 0x00CB0000u);
                        R.f(2, dir);
                        R.fbits(0, 0u);
                        FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                        g.write<float>(kPointX, c->f[0]);
                    }
                    return finish();
                }
                // 0x976900: within the lead, x = ball x + dir x lead
                R.s32(a0, ball);
                R.s32(v1, 0x00CB0000u);
                R.f(0, g.read<float>(kPointX));
                R.f(3, g.read<float>(ball + kBallX));
                c->f[0] = FPU_SUB_S(c->f[3], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                const int32_t lead = int32_t(k) * T.leadPerK + T.deepLeadBase;
                R.s32(v1, k << 7);
                R.s32(v1, uint32_t(lead));
                R.fbits(0, uint32_t(lead));
                c->f[2] = FPU_CVT_S_W(lead);
                const bool near = FPU_C_OLT_S(c->f[1], c->f[2]);
                R.fcc(near);
                if (near)
                {
                    hit(S_DeepLead);
                    R.s32(a0, 0x00CB0000u);
                    R.s32(v1, 0x00CB0000u);
                    R.f(1, dir);
                    R.fbits(0, 0u);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[3]));
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[2]));
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x976C50u, 0x976938u);
                }
                // 0x976938: the focus in his lane and the cone test: keep his own z
                const uint8_t side2 = g.read<uint8_t>(p + kSide);
                R.ze32(a1, side2);
                R.s32(v1, 0x00CB0000u);
                R.s32(v1, kFocusZ);
                R.f(0, g.read<float>(p + kZ));
                R.s32(a0, uint32_t(side2) << 2);
                R.s32(v1, kFocusZ + 4u * side2);
                R.f(1, g.read<float>(kFocusZ + 4u * side2));
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.s32(v1, bitsOf(T.laneWidth));
                R.fbits(0, bitsOf(T.laneWidth));
                const bool inLane = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(inLane);
                if (!inLane)
                    return finish();
                hit(S_LaneNear);
                R.s32(v0, uint32_t(side2) << 7);
                R.u64(a0, R(s1));
                R.u64(a1, R(v0) & 0xFFFFu);
                R.s32(a2, uint32_t(T.coneWidth));
                R.s32(a3, uint32_t(T.coneRange));
                PES6_CALL(fnConeTest, 0x976984u);
                if (R(v0) == 0u)
                    return finish();
                hit(S_KeepLane);
                R.f(0, g.read<float>(p + kZ));
                R.s32(v1, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                return finish();
            }
            // ---- phase 4 (kStrBox): attack the goal area for the cross
            hit(S_Box);
            {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint8_t ahead = g.read<uint8_t>(kPredictAhead);
                R.s32(v0, 0x00590000u);
                R.s32(a0, ball);
                R.ze32(v1, ahead);
                R.s32(v0, bitsOf(T.boxBallTenths));
                R.fbits(14, bitsOf(T.boxBallTenths));
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointX));
                R.s32(v0, uint32_t(ahead) << 2);
                R.s32(v0, ball + (uint32_t(ahead) << 2));
                R.f(13, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathX));
                PES6_CALL(fnLerpTenths, 0x9769C8u);
            }
            R.s32(v0, 0x00CB0000u);
            g.write<float>(kPointX, c->f[0]);
            // (s0 = k is never negative: the unsigned conversion at 0x9769E8 is not taken)
            R.fbits(0, R.u32(s0));
            c->f[14] = FPU_CVT_S_W(int32_t(R.u32(s0)));
            R.s32(v1, 0x00CB0000u);
            R.s32(v0, 0x463C0000u);
            R.f(0, dir);
            R.u64(a0, bitsOf(T.boxDepth));
            R.s32(v0, 0x00CB0000u);
            R.fbits(1, bitsOf(T.boxDepth));
            R.f(12, g.read<float>(kPointX));
            c->f[13] = FPU_MUL_S(c->f[1], c->f[0]);
            PES6_CALL(fnLerpTenths, 0x976A20u);
            R.s32(v1, 0x00CB0000u);
            R.s32(a0, 0x00CB0000u);
            g.write<float>(kPointX, c->f[0]);
            // the sign of the focus z and of the point's z
            auto signOf = [](float v) -> int32_t { return FPU_C_OLT_S(v, 0.0f) ? -1 : 1; };
            {
                const uint8_t s = g.read<uint8_t>(p + kSide);
                R.s32(a0, kFocusZ);
                R.ze32(v1, s);
                R.fbits(0, 0u);
                R.s32(v1, uint32_t(s) << 2);
                R.s32(v1, kFocusZ + 4u * s);
                R.f(1, g.read<float>(kFocusZ + 4u * s));
                const int32_t focusSign = signOf(c->f[1]);
                R.s32(a0, uint32_t(focusSign));
                R.s32(v1, 0x00CB0000u);
                R.f(12, g.read<float>(kPointZ));
                R.fbits(0, 0u);
                const int32_t zSign = signOf(c->f[12]);
                R.fcc(zSign < 0);
                R.s32(v1, uint32_t(zSign));
                if (zSign == focusSign)
                {
                    // 0x976C58: on the focus' side: toward the other side of the ball
                    hit(S_BoxFocusSide);
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint8_t ahead = g.read<uint8_t>(kPredictZAhead);
                    R.s32(v0, 0x00590000u);
                    R.s32(a0, ball);
                    R.ze32(v1, ahead);
                    R.s32(v0, bitsOf(T.boxAwayPercent));
                    R.fbits(14, bitsOf(T.boxAwayPercent));
                    R.s32(v0, uint32_t(ahead) << 2);
                    R.s32(v0, ball + (uint32_t(ahead) << 2));
                    R.f(0, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathZ));
                    c->f[13] = FPU_NEG_S(c->f[0]);
                    PES6_CALL(fnLerpPercent, 0x976C78u);
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                    PES6_BACK(0x976C84u, 0x976A94u);
                }
            }
            // 0x976A94: z halved; his own z when he is on the far side and nearer the focus
            {
                R.s32(a0, 0x00CB0000u);
                R.s32(v1, bitsOf(T.boxZDiv));
                R.f(1, g.read<float>(kPointZ));
                R.fbits(2, bitsOf(T.boxZDiv));
                R.fbits(0, 0u);
                R.s32(v1, 0x00CB0000u);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                R.s32(a0, kFocusZ);
                g.write<float>(kPointZ, c->f[1]);
                const uint8_t s = g.read<uint8_t>(p + kSide);
                R.ze32(v1, s);
                R.s32(v1, uint32_t(s) << 2);
                R.s32(v1, kFocusZ + 4u * s);
                R.f(1, g.read<float>(kFocusZ + 4u * s));
                const int32_t focusSign = signOf(c->f[1]);
                R.s32(a0, uint32_t(focusSign));
                R.f(2, g.read<float>(p + kZ));
                R.fbits(0, 0u);
                const int32_t ownSign = signOf(c->f[2]);
                R.fcc(ownSign < 0);
                R.s32(v1, uint32_t(ownSign));
                if (ownSign != focusSign)
                {
                    hit(S_BoxFarSide);
                    c->f[0] = FPU_SUB_S(c->f[2], c->f[1]);
                    c->f[3] = FPU_ABS_S(c->f[0]);
                    R.s32(v1, 0x00CB0000u);
                    R.f(0, g.read<float>(kPointZ));
                    c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                    c->f[0] = FPU_ABS_S(c->f[0]);
                    const bool nearer = FPU_C_OLT_S(c->f[3], c->f[0]);
                    R.fcc(nearer);
                    if (nearer)
                    {
                        hit(S_BoxOwnZ);
                        R.s32(v1, 0x00CB0000u);
                        g.write<float>(kPointZ, c->f[2]);
                    }
                }
            }
            // 0x976B3C: |z| at most the goal area's half width
            {
                R.s32(v1, 0x00CB0000u);
                R.f(1, g.read<float>(kPointZ));
                c->f[2] = FPU_ABS_S(c->f[1]);
                R.s32(v1, 0x45120000u);
                R.u64(v1, bitsOf(T.boxWidth));
                R.fbits(0, bitsOf(T.boxWidth));
                const bool within = FPU_C_OLE_S(c->f[2], c->f[0]);
                R.fcc(within);
                if (within)
                    return finish();
                hit(S_BoxClamp);
                R.fbits(0, 0u);
                const int32_t sign = signOf(c->f[1]);
                R.fcc(sign < 0);
                R.s32(v1, uint32_t(sign));
                R.fbits(0, uint32_t(sign));
                c->f[1] = FPU_CVT_S_W(sign);
                R.s32(v1, 0x45120000u);
                R.u64(a0, bitsOf(T.boxWidth));
                R.s32(v1, 0x00CB0000u);
                R.fbits(0, bitsOf(T.boxWidth));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                g.write<float>(kPointZ, c->f[0]);
            }
            return finish();
        }

        // =============================================================================================================
        // 0x975DE0 Pes6AiRole_FullBackOverlap (a0 = the player of the team with the ball; roles 8-9, the full-backs)
        //   k (0..3): his arrow class (0x90B990: forward arrows 2, the others 1 unless 0x98F750 [?]; none 0) + 1 when
        //   0x90B8B0(p, 1) (+0x1FD) says 2; k = 0 unless his team's defenders (role < 10) within 4096 of the own line
        //   (0x904C00) outnumber the opponents' forwards (role >= 29) within 6144 of it (0x904D10) by one or more.
        //   With k > 0 and the ball ahead (dir x ball x > 1683.125 - 768 x level):
        //   - on the ball's side (z on the focus' side): x 15k % toward ball x + dir x 24 x (10 x level + attack): he
        //     overlaps past the ball;
        //   - on the far side only when one of his team's 4 manual strategies (0xCB52BF + 4 x team) is 2 for role 9 or 3
        //     for role 8: x 10k % toward the same point and z = +-5160 (out wide on his flank).
        //   Always: |x| at most 9241.
        constexpr uint32_t kStrategies = 0x00CB52BFu; // u8[2][4] by team: the manual strategies (0x984E90)
        constexpr uint32_t fnSupportClass = 0x90B990u; // (p): +0x1DC 0/1/7 -> 0; 3/4/5 -> 2; else 1
        constexpr uint32_t fnZone3008 = 0x98F750u;    // (p): a ball-zone test (+-3008 by side) [?]
        constexpr uint32_t fnBackCount = 0x904C00u;   // (id, 1): his team's role < 10 within 4096 of 0x591E90[side]
        constexpr uint32_t fnOpponentKeeper = 0xAFBA70u; // (id): the other team's first record (12 or 1)
        constexpr uint32_t fnForwardCount = 0x904D10u; // (id, 1): that team's role >= 29 within 6144 of the other line
        enum FullBackPath : int
        {
            F_Class0, F_Class1, F_Class1Zone, F_Class2, F_SecondArrow, F_Outnumbered, F_NoK, F_BallBehind, F_BallSide,
            F_FarSide, F_Strategy, F_NoStrategy, F_InDepth, F_Clamp, F_Count
        };
        const char *const kFullBackNames[F_Count] = {"class0", "class1", "class1Zone", "class2", "secondArrow",
                                                     "outnumbered", "noK", "ballBehind", "ballSide", "farSide",
                                                     "strategy", "noStrategy", "inDepth", "clamp"};
        uint64_t g_fullBackHits[F_Count];
        const Coverage g_fullBackCov{"0x975DE0 Pes6AiRole_FullBackOverlap", kFullBackNames, g_fullBackHits, F_Count};
        Result fullBackOverlap(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::FullBackTuning &T = ai::fullBackTuning();
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            auto hit = [](int path) { ++g_fullBackHits[path]; };
            // footprint: the prologue (frame of 64: ra, s2-s0 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s1, R(a0));
            R.u64(s0, 0);
            auto finish = [&]() -> Result { // 0x976264
                R.u64(ra, g.read<uint64_t>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 64u);
                c->branch_pc = 0x00976274u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);

            // ---- k
            PES6_CALL(fnSupportClass, 0x975DF8u);
            {
                const uint32_t cls = uint32_t(R(v0) & 0xFFu);
                R.u64(v1, cls);
                if (cls == 0u)
                    hit(F_Class0);
                else if (cls == 1u)
                {
                    R.s32(v0, 1u);
                    R.u64(a0, R(s1));
                    PES6_CALL(fnZone3008, 0x975E34u);
                    R.u64(v0, R(v0) & 0xFFu);
                    if (R(v0) == 0u)
                    {
                        hit(F_Class1);
                        R.s32(s0, uint32_t(T.classK[1]));
                    }
                    else
                        hit(F_Class1Zone);
                }
                else
                {
                    R.s32(v0, 1u);
                    R.s32(v0, 2u);
                    if (cls == 2u)
                    {
                        hit(F_Class2);
                        R.u64(s0, uint64_t(int64_t(T.classK[2])));
                    }
                }
                R.u64(a0, R(s1));
            }
            R.s32(a1, 1u);
            PES6_CALL(fnArrowClass, 0x975E50u);
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v0, 2u);
            if (R(v1) == 2u)
            {
                hit(F_SecondArrow);
                R.s32(s0, R.u32(s0) + uint32_t(T.secondArrowK));
            }
            const uint8_t id = g.read<uint8_t>(p + 0x00u);
            R.ze32(a0, id);
            R.s32(a1, 1u);
            PES6_CALL(fnBackCount, 0x975E70u);
            R.ze32(a0, id);
            R.u64(s2, R(v0) & 0xFFu);
            PES6_CALL(fnOpponentKeeper, 0x975E7Cu);
            R.u64(a0, R(v0));
            R.s32(a1, 1u);
            PES6_CALL(fnForwardCount, 0x975E88u);
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v1, R.u32(v1) + 1u);
            const bool outnumbered = int64_t(R(s2)) < int64_t(R(v1));
            R.u64(at, outnumbered ? 1u : 0u);
            if (outnumbered)
            {
                hit(F_Outnumbered);
                R.u64(s0, 0);
            }
            const int32_t k = int32_t(R.u32(s0));
            bool runForward = R(s0) != 0u;
            if (!runForward)
                hit(F_NoK);
            uint32_t team = 0;
            if (runForward)
            {
                // the ball far enough ahead
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                team = g.read<uint8_t>(p + kTeam);
                const uint8_t level = g.read<uint8_t>(kTeamLevel + team);
                R.s32(a0, 0x00CB0000u);
                R.s32(a2, ball);
                R.f(2, dir);
                R.s32(a1, 0x00590000u);
                R.ze32(v1, team);
                R.s32(a1, kTeamLevel);
                R.f(1, g.read<float>(ball + kBallX));
                R.s32(a0, 0x44D20000u);
                R.u64(a0, bitsOf(T.ballAheadBase));
                R.fbits(0, bitsOf(T.ballAheadBase));
                R.s32(a0, kTeamLevel + team);
                R.ze32(a1, level);
                c->f[2] = FPU_MUL_S(c->f[2], c->f[1]);
                const int32_t back = int32_t(level) * T.ballAheadPerLevel;
                R.s32(a0, uint32_t(back));
                R.fbits(1, uint32_t(back));
                c->f[1] = FPU_CVT_S_W(back);
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                const bool behind = FPU_C_OLE_S(c->f[2], c->f[0]);
                R.fcc(behind);
                if (behind)
                {
                    hit(F_BallBehind);
                    runForward = false;
                }
            }
            if (runForward)
            {
                // on the ball's side (the point's z on the focus' side)?
                const uint8_t side = g.read<uint8_t>(p + kSide);
                R.ze32(a1, side);
                R.s32(a0, kFocusZ);
                R.fbits(0, 0u);
                R.s32(a1, uint32_t(side) << 2);
                R.s32(a0, kFocusZ + 4u * side);
                R.f(1, g.read<float>(kFocusZ + 4u * side));
                const int32_t focusSign = FPU_C_OLT_S(c->f[1], c->f[0]) ? -1 : 1;
                R.s32(a1, uint32_t(focusSign));
                R.s32(a0, 0x00CB0000u);
                R.f(1, g.read<float>(kPointZ));
                R.fbits(0, 0u);
                const bool zNeg = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(zNeg);
                const int32_t zSign = zNeg ? -1 : 1;
                R.s32(a0, uint32_t(zSign));
                const bool ballSide = zSign == focusSign;
                bool strategy = false;
                if (!ballSide)
                {
                    // 0x975F70: the far side only with a manual strategy for his flank
                    hit(F_FarSide);
                    R.s32(a0, 0x00CB0000u);
                    R.s32(a1, team << 2);
                    R.s32(a0, kStrategies - 31u);
                    R.u64(t3, 0);
                    R.s32(t2, kStrategies - 31u + 4u * team);
                    R.u64(t4, 0);
                    R.s32(t0, 3u);
                    R.s32(a2, 1u);
                    R.s32(a1, 9u);
                    R.s32(a3, 8u);
                    R.s32(t1, 2u);
                    for (;;)
                    {
                        const uint8_t s = g.read<uint8_t>(R.u32(t2) + 31u);
                        R.ze32(a0, s);
                        // (strategy farStrategy[1] for role 9 is tested first, then farStrategy[0] for role 8)
                        const int which = s == T.farStrategy[1] ? 1 : s == T.farStrategy[0] ? 0 : -1;
                        if (which >= 0)
                        {
                            const uint8_t role = g.read<uint8_t>(p + kRole);
                            R.ze32(a0, role);
                            if (role == T.farStrategyRole[which])
                                R.u64(t3, R(a2));
                        }
                        R.s32(t4, R.u32(t4) + 1u);
                        const bool more = int64_t(R(t4)) < 4;
                        R.u64(a0, more ? 1u : 0u);
                        R.s32(t2, R.u32(t2) + 1u);
                        if (!more)
                            break;
                        PES6_BACK(0x975FE8u, 0x975F9Cu);
                    }
                    strategy = R(t3) != 0u;
                    hit(strategy ? F_Strategy : F_NoStrategy);
                    if (!strategy)
                    {
                        R.s32(s0, R.u32(s0) - 1u);
                        runForward = false;
                    }
                }
                else
                    hit(F_BallSide);
                if (runForward)
                {
                    // the squad's attack ability, then x toward the point past the ball
                    const uint8_t slot = g.read<uint8_t>(p + kSlot);
                    const uint32_t squad = squadOf(uint8_t(team), slot);
                    const uint8_t raw = g.read<uint8_t>(squad + kSquadAttack);
                    // footprint: the squad address as the original computes it
                    R.s32(v0, team << 4);
                    R.ze32(a2, slot);
                    R.s32(a0, team * 15u);
                    R.s32(a1, uint32_t(T.attackBase));
                    R.s32(v0, kSquads + team * kSquadTeamStride);
                    R.s32(v1, slot * kSquadPlayerStride);
                    R.ze32(v0, raw);
                    R.u64(a0, raw & 0x7Fu);
                    PES6_CALL(fnRescale, ballSide ? 0x9761D8u : 0x976048u);
                    const int32_t ability = int32_t(R.u32(v0));
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint8_t level = g.read<uint8_t>(kTeamLevel + team);
                    const int32_t percent = k * (ballSide ? T.ballSidePercentPerK : T.farSidePercentPerK);
                    const int32_t weight = int32_t(level) * T.leadLevelWeight + ability;
                    const int32_t lead = weight * T.leadUnit;
                    R.s32(v1, 0x00CB0000u);
                    R.s32(a2, 0x00590000u);
                    R.f(2, dir);
                    R.s32(a1, ball);
                    R.ze32(a3, team);
                    R.s32(a2, kTeamLevel);
                    R.fbits(0, uint32_t(percent));
                    R.f(1, g.read<float>(ball + kBallX));
                    c->f[14] = FPU_CVT_S_W(percent);
                    R.f(12, g.read<float>(kPointX));
                    R.fbits(0, 0u);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                    if (ballSide)
                    {
                        R.s32(a0, uint32_t(percent));
                        R.s32(v1, kTeamLevel + team);
                        R.ze32(a0, level);
                        R.s32(v1, uint32_t(weight));
                    }
                    else
                    {
                        R.s32(v1, 0x00CB0000u);
                        R.s32(a0, kTeamLevel + team);
                        R.ze32(a2, level);
                        R.s32(a0, uint32_t(weight));
                    }
                    R.s32(v0, uint32_t(lead));
                    R.fbits(3, uint32_t(lead));
                    c->f[3] = FPU_CVT_S_W(lead);
                    c->f[13] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                    PES6_CALL(fnLerpPercent, ballSide ? 0x976250u : 0x9760BCu);
                    if (ballSide)
                    {
                        R.s32(v1, 0x00CB0000u);
                        g.write<float>(kPointX, c->f[0]);
                        PES6_BACK(0x97625Cu, 0x97611Cu);
                    }
                    else
                    {
                        // out wide on his flank
                        R.s32(v1, 0x00CB0000u);
                        R.s32(a0, 0x00CB0000u);
                        R.f(1, g.read<float>(kPointZ));
                        g.write<float>(kPointX, c->f[0]);
                        R.fbits(0, 0u);
                        const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(neg);
                        const int32_t sign = neg ? -1 : 1;
                        R.s32(v1, uint32_t(sign));
                        R.fbits(0, uint32_t(sign));
                        c->f[1] = FPU_CVT_S_W(sign);
                        R.s32(v1, 0x45A10000u);
                        R.u64(a0, bitsOf(T.farSideWidth));
                        R.s32(v1, 0x00CB0000u);
                        R.fbits(0, bitsOf(T.farSideWidth));
                        c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                        g.write<float>(kPointZ, c->f[0]);
                    }
                }
            }
            // 0x97611C: |x| at most maxDepth
            R.s32(v1, 0x00CB0000u);
            R.f(1, g.read<float>(kPointX));
            c->f[2] = FPU_ABS_S(c->f[1]);
            R.s32(v1, 0x46100000u);
            R.u64(v1, bitsOf(T.maxDepth));
            R.fbits(0, bitsOf(T.maxDepth));
            const bool within = FPU_C_OLE_S(c->f[2], c->f[0]);
            R.fcc(within);
            if (within)
            {
                hit(F_InDepth);
                return finish();
            }
            hit(F_Clamp);
            R.fbits(0, 0u);
            const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
            R.fcc(neg);
            const int32_t sign = neg ? -1 : 1;
            R.s32(v1, uint32_t(sign));
            R.fbits(0, uint32_t(sign));
            c->f[1] = FPU_CVT_S_W(sign);
            R.s32(v1, 0x46100000u);
            R.u64(a0, bitsOf(T.maxDepth));
            R.s32(v1, 0x00CB0000u);
            R.fbits(0, bitsOf(T.maxDepth));
            c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
            g.write<float>(kPointX, c->f[0]);
            return finish();
        }

        // =============================================================================================================
        // 0x975950 Pes6AiRole_BackLine (a0 = the player of the team with the ball; roles 0-7 and any role outside the
        //   table: the defenders)
        //   1. With the team task byte 0xCB52BB set, somebody on the ball and the ball in play: x = ball x - dir x 3584
        //      (less when his z is farther from the ball's than... |his z - ball z| 2048..4096 ramps it to 0 when the
        //      ball is nearer the centre than he is), never deeper than 10649; when his own keeper (0xAFBAB0) holds
        //      the ball and z is within 5120 of the ball's, z 6/10 toward ball z +-5120 (he opens wide for the
        //      throw); never past halfway (x = 0). Done.
        //   2. Else, nobody on the ball and the point ahead of the ball: x = (30 + cover / 3) % from his x toward ball
        //      x - dir x 1024 (cover = 0xCB530B[team], 0x904E20).
        //   3. The line limit L by role: 0 -> 0; 4 -> -1024; 5 -> 768; 1-3, 6, 7 -> 1024 with the ball past 6016
        //      ahead (0x98F410), 512 past 3008 (0x98F4A0), else -1024; then L -= 980 + 20 x (50 - t / 2), t = the
        //      tactics' value 0x290B80 [?]; with his channel +0x201 below 5 the point stays within 4096 of his x;
        //      dir x x at most L.
        constexpr uint32_t kHoldTask = 0x00CB52BBu;   // u8: a team task byte (0x91FDF0 / 0x921030 timers) [?]
        constexpr uint32_t kBallOwner = 0x00591E4Cu;  // u8: the id on the ball, 0 = none
        constexpr uint32_t kCover = 0x00CB530Bu;      // u8[2] by team: the cover value (0x904E20)
        constexpr uint32_t kTeamTactics = 0x005A216Fu, kTeamTactics2 = 0x005A2183u, kTeamTacticsStride = 360u; // [?]
        constexpr uint32_t kBackRoleTable = 0x00CA9FB0u; // game.ovl data: u32[8] by role -> the case label
        constexpr uint32_t kBlZero = 0x975C5Cu, kBlZone = 0x975C3Cu, kBlRole4 = 0x975C1Cu, kBlRole5 = 0x975C2Cu;
        constexpr uint32_t kChannelSet = 0x201u;
        constexpr uint32_t fnInPlay = 0xA07B40u;        // the ball in play
        constexpr uint32_t fnOwnKeeper = 0xAFBAB0u;     // (id): the first id of his team (1 or 12)
        constexpr uint32_t fnBallPast6016 = 0x98F410u;  // (p): the ball (as p's team sees it) past +-6016 ahead
        constexpr uint32_t fnTeamValue = 0x290B80u;     // (a, b): a team table lookup [?]
        enum BackLinePath : int
        {
            B_Hold, B_HoldRamp, B_HoldFar, B_HoldDeep, B_KeeperBall, B_KeeperSpread, B_PastHalfway, B_HoldDone,
            B_Loose, B_LoosePull, B_RoleOut, B_RoleZero, B_Role4, B_Role5, B_Zone6016, B_Zone3008, B_ZoneNone,
            B_StepLimit, B_LineLimit, B_Count
        };
        const char *const kBackLineNames[B_Count] = {"hold", "holdRamp", "holdFar", "holdDeep", "keeperBall",
                                                     "keeperSpread", "pastHalfway", "holdDone", "loose", "loosePull",
                                                     "roleOut", "roleZero", "role4", "role5", "zone6016", "zone3008",
                                                     "zoneNone", "stepLimit", "lineLimit"};
        uint64_t g_backLineHits[B_Count];
        const Coverage g_backLineCov{"0x975950 Pes6AiRole_BackLine", kBackLineNames, g_backLineHits, B_Count};
        Result backLine(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::BackLineTuning &T = ai::backLineTuning();
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 8u; ++i) // (a role target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kBackRoleTable + 4u * i);
                if (label != kBlZero && label != kBlZone && label != kBlRole4 && label != kBlRole5)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_backLineHits[path]; };
            // footprint: the prologue (frame of 48: ra, s0 as a quadword, f20)
            R.s32(spr, sp);
            R.s32(v0, 0x00CB0000u);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 0, c->f[20]);
            auto finish = [&]() -> Result { // 0x975DC4
                R.u64(ra, g.read<uint64_t>(sp + 32));
                c->f[20] = g.read<float>(sp + 0);
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + 48u);
                c->branch_pc = 0x00975DD0u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            auto wholeAbs = [&](float v, int reg) { // cvt.w.s, mfc1, |.| (negu when <= 0)
                const int32_t w = FPU_CVT_W_S(v);
                R.fbits(0, uint32_t(w));
                R.s32(reg, uint32_t(w));
                if (w <= 0)
                    R.s32(reg, 0u - uint32_t(w));
            };

            // ---- 1. the team holds the ball (with the task byte): stay behind it
            const uint8_t task = g.read<uint8_t>(kHoldTask);
            R.ze32(v0, task);
            R.u64(s0, R(a0));
            bool hold = task != 0u;
            if (hold)
            {
                R.s32(v0, 0x00590000u);
                R.ze32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v0) == 0u)
                    hold = false;
                else
                {
                    PES6_CALL(fnInPlay, 0x975980u);
                    hold = R(v0) != 0u;
                }
            }
            if (hold)
            {
                hit(B_Hold);
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(a1, ball);
                R.f(2, g.read<float>(ball + kBallZ));
                wholeAbs(c->f[2], v1);
                R.s32(a0, uint32_t(T.holdBehind));
                R.f(1, g.read<float>(p + kZ));
                wholeAbs(c->f[1], v0);
                // nearer the centre than him (whole units): ramp by |his z - ball z|
                R.u64(at, int64_t(R(v1)) < int64_t(R(v0)) ? 1u : 0u);
                if (R(at) != 0u)
                {
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[2]);
                    wholeAbs(c->f[0], v0);
                    R.u64(at, R(v0) < 4097u ? 1u : 0u);
                    if (R(at) == 0u)
                    {
                        hit(B_HoldFar);
                        R.u64(a0, 0);
                    }
                    else
                    {
                        R.u64(at, R(v0) < 2049u ? 1u : 0u);
                        if (R(at) == 0u)
                        {
                            hit(B_HoldRamp);
                            const uint32_t over = R.u32(v0) - 2048u;
                            R.s32(a0, over);
                            R.s32(v1, over * 14u);
                            R.s32(v0, uint32_t(T.holdBehind));
                            R.s32(v1, (over * 14u) >> 3);
                            R.s32(a0, uint32_t(T.holdBehind) - ((over * 14u) >> 3));
                        }
                    }
                }
                // (a0 is never negative here: the unsigned conversion at 0x975A3C is not taken)
                const int32_t behind = int32_t(R.u32(a0));
                R.fbits(0, uint32_t(behind));
                c->f[4] = FPU_CVT_S_W(behind);
                R.s32(v0, 0x00CB0000u);
                R.s32(v1, 0xC6260000u);
                R.f(3, dir);
                const float deep = FPU_NEG_S(T.maxDeep);
                R.u64(v1, uint64_t(int64_t(int32_t(bitsOf(deep)))));
                R.f(2, g.read<float>(ball + kBallX));
                R.fbits(1, 0u);
                R.fbits(0, bitsOf(deep));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[2]));
                c->f[1] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[3]));
                g.write<float>(kPointX, c->f[1]);
                c->f[1] = FPU_MUL_S(c->f[3], c->f[1]);
                const bool tooDeep = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(tooDeep);
                if (tooDeep)
                {
                    hit(B_HoldDeep);
                    c->f[0] = FPU_MUL_S(c->f[0], c->f[3]);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x975D78u, 0x975A90u);
                }
                // 0x975A90: his keeper on the ball: open wide
                R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                R.s32(v0, 0x00590000u);
                R.ze32(s0, g.read<uint8_t>(kBallOwner)); // (s0 = the owner from here on)
                PES6_CALL(fnOwnKeeper, 0x975A98u);
                R.u64(v1, R(v0) & 0xFFu);
                if (R(s0) == R(v1))
                {
                    hit(B_KeeperBall);
                    const uint32_t ball2 = g.read<uint32_t>(kBallPtr);
                    R.s32(a0, ball2);
                    R.s32(v1, 0x00CB0000u);
                    R.f(12, g.read<float>(kPointZ));
                    R.f(2, g.read<float>(ball2 + kBallZ));
                    c->f[1] = FPU_SUB_S(c->f[12], c->f[2]);
                    wholeAbs(c->f[1], v1);
                    R.u64(at, int64_t(R(v1)) < int64_t(T.keeperSpread) ? 1u : 0u);
                    if (R(at) != 0u)
                    {
                        hit(B_KeeperSpread);
                        R.fbits(0, 0u);
                        const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(neg);
                        const int32_t sign = neg ? -1 : 1;
                        R.s32(a0, uint32_t(sign));
                        const int32_t off = sign * T.keeperSpread;
                        R.s32(v1, uint32_t(sign * 5));
                        R.s32(v0, bitsOf(T.keeperSpreadTenths));
                        R.s32(v1, uint32_t(off));
                        R.fbits(0, uint32_t(off));
                        R.fbits(14, bitsOf(T.keeperSpreadTenths));
                        c->f[0] = FPU_CVT_S_W(off);
                        c->f[13] = FPU_ADD_S(c->f[2], c->f[0]);
                        PES6_CALL(fnLerpTenths, 0x975B14u);
                        R.s32(v1, 0x00CB0000u);
                        g.write<float>(kPointZ, c->f[0]);
                    }
                }
                // 0x975B24: never past halfway
                R.s32(a0, 0x00CB0000u);
                R.s32(v1, 0x00CB0000u);
                R.f(2, g.read<float>(kPointX));
                R.f(1, dir);
                R.fbits(0, 0u);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                const bool ownHalf = FPU_C_OLE_S(c->f[1], c->f[0]);
                R.fcc(ownHalf);
                if (!ownHalf)
                {
                    hit(B_PastHalfway);
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x975D84u, 0x975B4Cu);
                }
                hit(B_HoldDone);
                return finish();
            }

            // ---- 2. a loose ball behind the point: toward a spot behind the ball
            R.s32(v0, 0x00590000u);
            R.ze32(v0, g.read<uint8_t>(kBallOwner));
            if (R(v0) == 0u)
            {
                hit(B_Loose);
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(v0, 0x00CB0000u);
                R.s32(v1, ball);
                R.f(3, dir);
                R.f(2, g.read<float>(ball + kBallX));
                R.f(0, g.read<float>(kPointX));
                c->f[1] = FPU_MUL_S(c->f[0], c->f[3]);
                c->f[0] = FPU_MUL_S(c->f[2], c->f[3]);
                const bool behindBall = FPU_C_OLE_S(c->f[1], c->f[0]);
                R.fcc(behindBall);
                if (!behindBall)
                {
                    hit(B_LoosePull);
                    const uint8_t team = g.read<uint8_t>(p + kTeam);
                    const uint8_t cover = g.read<uint8_t>(kCover + team);
                    const int32_t percent = int32_t(cover) / T.looseCoverDiv + T.loosePercentBase;
                    R.ze32(a0, team);
                    R.s32(v1, kCover + team);
                    R.u64(v0, 0x55555556u);
                    R.ze32(v1, cover);
                    const int64_t m = int64_t(0x55555556) * int32_t(cover);
                    c->lo = uint64_t(int64_t(int32_t(m)));
                    c->hi = uint64_t(int64_t(int32_t(m >> 32)));
                    R.s32(a0, uint32_t(cover) >> 31);
                    R.u64(v1, c->hi);
                    R.s32(v0, bitsOf(T.looseBehind));
                    R.fbits(1, bitsOf(T.looseBehind));
                    R.fbits(0, 0u);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[2]));
                    R.s32(v0, uint32_t(percent));
                    R.fbits(0, uint32_t(percent));
                    R.f(12, g.read<float>(p + kX));
                    c->f[14] = FPU_CVT_S_W(percent);
                    c->f[13] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[3]));
                    PES6_CALL(fnLerpPercent, 0x975BE0u);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                }
            }

            // ---- 3. the line limit by role
            const uint8_t role = g.read<uint8_t>(p + kRole);
            R.ze32(v0, role);
            R.u64(at, role < 8u ? 1u : 0u);
            uint32_t label = kBlZero;
            if (role < 8u)
            {
                label = g.read<uint32_t>(kBackRoleTable + 4u * role);
                R.s32(v1, kBackRoleTable);
                R.s32(v0, kBackRoleTable + 4u * role);
                R.s32(v0, label);
            }
            else
                hit(B_RoleOut);
            if (label == kBlRole4)
            {
                hit(B_Role4);
                R.s32(v0, bitsOf(T.limitRole4));
                R.fbits(20, bitsOf(T.limitRole4));
            }
            else if (label == kBlRole5)
            {
                hit(B_Role5);
                R.s32(v0, bitsOf(T.limitRole5));
                R.fbits(20, bitsOf(T.limitRole5));
            }
            else if (label == kBlZone)
            {
                R.u64(a0, R(s0));
                PES6_CALL(fnBallPast6016, 0x975C3Cu);
                if (R(v0) != 0u)
                {
                    hit(B_Zone6016);
                    R.s32(v0, bitsOf(T.limitZone[0]));
                    R.fbits(20, bitsOf(T.limitZone[0]));
                }
                else
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnBallInAttackZone, 0x975D8Cu);
                    const int zone = R(v0) != 0u ? 1 : 2;
                    hit(zone == 1 ? B_Zone3008 : B_ZoneNone);
                    R.s32(v0, bitsOf(T.limitZone[zone]));
                    R.fbits(20, bitsOf(T.limitZone[zone]));
                    PES6_BACK(zone == 1 ? 0x975DA4u : 0x975DB0u, 0x975C60u);
                }
            }
            else
            {
                if (role < 8u)
                    hit(B_RoleZero);
                R.fbits(20, bitsOf(T.limitDefault));
            }
            // 0x975C60: minus the tactics' share
            {
                const uint8_t team = g.read<uint8_t>(p + kTeam);
                const uint8_t t1 = g.read<uint8_t>(kTeamTactics + team * kTeamTacticsStride);
                const uint8_t t2b = g.read<uint8_t>(kTeamTactics2 + team * kTeamTacticsStride);
                R.ze32(a1, team);
                R.s32(v0, bitsOf(T.limitBase));
                R.fbits(0, bitsOf(T.limitBase));
                R.s32(v1, kTeamTactics);
                R.s32(v0, kTeamTactics2);
                c->f[20] = FPU_SUB_S(c->f[20], c->f[0]);
                R.s32(a0, team * kTeamTacticsStride);
                R.ze32(v1, t1);
                R.ze32(a1, t2b);
                R.s32(v0, uint32_t(t1) + 33u);
                R.u64(a0, R(v0) & 0xFFu);
                PES6_CALL(fnTeamValue, 0x975CA8u);
                const uint32_t value = uint32_t(R(v0) & 0xFFu);
                const int32_t share = (T.limitTacticBase - int32_t(value >> 1)) * T.limitTactic;
                R.u64(v1, value);
                R.s32(a0, 50u);
                R.s32(a1, value >> 1);
                R.s32(a1, uint32_t(T.limitTacticBase) - (value >> 1));
                const uint8_t channel = g.read<uint8_t>(p + kChannelSet);
                R.ze32(v1, channel);
                R.s32(a0, uint32_t(share));
                R.fbits(0, uint32_t(share));
                c->f[0] = FPU_CVT_S_W(share);
                R.u64(at, channel < 5u ? 1u : 0u);
                c->f[20] = FPU_SUB_S(c->f[20], c->f[0]);
                if (channel < 5u)
                {
                    // within stepMax of his x
                    R.s32(v1, 0x00CB0000u);
                    R.f(2, g.read<float>(p + kX));
                    R.f(1, g.read<float>(kPointX));
                    c->f[0] = FPU_SUB_S(c->f[2], c->f[1]);
                    wholeAbs(c->f[0], v1);
                    R.u64(at, int64_t(R(v1)) < int64_t(T.stepMax) + 1 ? 1u : 0u);
                    if (R(at) == 0u)
                    {
                        hit(B_StepLimit);
                        c->f[1] = FPU_SUB_S(c->f[1], c->f[2]);
                        R.fbits(0, 0u);
                        const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(neg);
                        const int32_t sign = neg ? -1 : 1;
                        R.s32(v1, uint32_t(sign));
                        const int32_t step = sign * T.stepMax;
                        R.s32(a0, uint32_t(step));
                        R.fbits(0, uint32_t(step));
                        R.s32(v1, 0x00CB0000u);
                        c->f[0] = FPU_CVT_S_W(step);
                        c->f[0] = FPU_ADD_S(c->f[2], c->f[0]);
                        g.write<float>(kPointX, c->f[0]);
                    }
                }
            }
            // 0x975D4C: dir x x at most the limit
            R.s32(a0, 0x00CB0000u);
            R.s32(v1, 0x00CB0000u);
            R.f(1, dir);
            R.f(0, g.read<float>(kPointX));
            c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
            const bool within = FPU_C_OLE_S(c->f[0], c->f[20]);
            R.fcc(within);
            if (!within)
            {
                hit(B_LineLimit);
                c->f[0] = FPU_MUL_S(c->f[20], c->f[1]);
                R.s32(v1, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
                PES6_BACK(0x975DBCu, 0x975D6Cu);
            }
            return finish();
        }

        // =============================================================================================================
        // 0x974B50 Pes6AiRole_DefendLine (a0 = the player of the team without the ball; roles 1-3 and 6-7)
        //   First z x 4/5 (narrower). Then by his team phase:
        //   0: when 0x98F6C0 [?] a point deeper than the opponents' most advanced man (0x591E80[other side]) goes up to
        //      his x; nobody on the ball: z 2/10 toward his own z and x (7 - cover / 14) tenths toward that man; then
        //      as 1 after the ball test below;
        //   0 (with an owner) and 1: unless 0x990750(side, 1024) [?: one of his side near the ball], with
        //      0x990750(other side, 2048) a point ahead of the ball comes back to the ball's x; then z 1/10 toward the
        //      focus z and x 3/10 toward his line 0x591E90[side];
        //   2: z 1/10 toward the centre and 2/10 toward the focus z, x 3/10 toward his line, |x| at most 9241;
        //   3: the same z; x 3/10 toward his line when he is the side's deepest outfielder (0x914930), else 5/10;
        //      |x| at most 9241;
        //   4: z 4/10 toward the centre; x = (x + ball x - dir x 768) / 2, then 5/10 toward his line;
        //   5: z 4/10 toward the centre; unless the opponents have broken through (gp-31080 flag), x 5/10 toward his
        //      line.
        //   Then 0x975170 (p) [?] and never past halfway (x = 0).
        constexpr uint32_t kDefLinePhaseTable = 0x00CA9F50u; // game.ovl data: u32[6] by phase -> the case label
        constexpr uint32_t kDlPhase0 = 0x974BC8u, kDlPhase1 = 0x974CD0u, kDlPhase2 = 0x974D3Cu, kDlPhase3 = 0x974E28u,
                           kDlPhase4 = 0x974F6Cu, kDlPhase5 = 0x97500Cu;
        constexpr uint32_t kFrontX = 0x00591E80u;     // float[2] by side: the side's most advanced outfielder's x
        constexpr uint32_t kLineX = 0x00591E90u;      // float[2] by side: the side's offside line (0x907230)
        constexpr uint32_t kBreakState = 0x003E7A08u; // *(gp - 31080): per side breakaway flags [0..1]
        constexpr uint32_t fnPhase0Test = 0x98F6C0u;  // (p) [?]
        constexpr uint32_t fnNearSpot = 0x990750u;    // (side, radius, f12 x, f13 z): a player of that side near [?]
        constexpr uint32_t fnLastDefender = 0x914930u; // (side): the id of the side's deepest outfield player
        constexpr uint32_t fnAfterDefend = 0x975170u; // (p): the defenders' common touch [?]
        enum DefendLinePath : int
        {
            D_PhaseOut, D_Phase0, D_Phase0Test, D_UpToFront, D_Loose, D_Phase1, D_OwnNear, D_OtherNear, D_BackToBall,
            D_Phase2, D_Phase3, D_Deepest, D_NotDeepest, D_Phase4, D_Phase5, D_BrokenThrough, D_ClampDepth,
            D_PastHalfway, D_Count
        };
        const char *const kDefendLineNames[D_Count] = {"phaseOut", "phase0", "phase0Test", "upToFront", "loose",
                                                       "phase1", "ownNear", "otherNear", "backToBall", "phase2",
                                                       "phase3", "deepest", "notDeepest", "phase4", "phase5",
                                                       "brokenThrough", "clampDepth", "pastHalfway"};
        uint64_t g_defendLineHits[D_Count];
        const Coverage g_defendLineCov{"0x974B50 Pes6AiRole_DefendLine", kDefendLineNames, g_defendLineHits, D_Count};
        Result defendLine(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::DefendLineTuning &T = ai::defendLineTuning();
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 6u; ++i) // (a phase target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kDefLinePhaseTable + 4u * i);
                if (label != kDlPhase0 && label != kDlPhase1 && label != kDlPhase2 && label != kDlPhase3 &&
                    label != kDlPhase4 && label != kDlPhase5)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_defendLineHits[path]; };
            // footprint: the prologue (frame of 48: ra, s1, s0 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            auto finish = [&]() -> Result { // 0x9750A8
                R.u64(ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 48u);
                c->branch_pc = 0x00975160u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            const uint8_t side = g.read<uint8_t>(p + kSide);
            // f0 = lerp(point, table[side], tenths) (0x983610): the two register shapes of the original
            auto towardA = [&](uint32_t table, float tenths, uint32_t point, uint32_t site) -> bool { // a0 = table
                R.f(12, g.read<float>(point));
                R.s32(a0, table);
                R.ze32(a1, side);
                R.s32(v1, bitsOf(tenths));
                R.fbits(14, bitsOf(tenths));
                R.s32(v0, table + 4u * side);
                R.f(13, g.read<float>(table + 4u * side));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpTenths, site);
            };
            auto towardB = [&](uint32_t table, float tenths, uint32_t point, uint32_t site) -> bool { // v1 = table
                R.s32(v1, table);
                R.fbits(14, bitsOf(tenths));
                R.ze32(a0, side);
                R.f(12, g.read<float>(point));
                R.s32(v0, table + 4u * side);
                R.f(13, g.read<float>(table + 4u * side));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpTenths, site);
            };
            auto towardCentre = [&](float tenths, uint32_t site) -> bool { // z toward 0
                R.s32(v0, bitsOf(tenths));
                R.fbits(14, bitsOf(tenths));
                R.fbits(13, 0u);
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointZ));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpTenths, site);
            };
            // |x| at most maxDepth; xInF1: the shape of phase 3 (x in f1, the limit in f0), else phase 2's
            auto clampDepth9241 = [&](bool xInF1) {
                const float x = g.read<float>(kPointX);
                const int fx = xInF1 ? 1 : 0, fl = xInF1 ? 0 : 1;
                R.f(fx, x);
                c->f[2] = FPU_ABS_S(x);
                R.s32(v0, 0x46100000u);
                R.u64(v0, bitsOf(T.maxDepth));
                R.fbits(fl, bitsOf(T.maxDepth));
                const bool within = FPU_C_OLE_S(c->f[2], c->f[fl]);
                R.fcc(within);
                if (within)
                    return;
                hit(D_ClampDepth);
                R.fbits(fl, 0u);
                const bool neg = FPU_C_OLT_S(c->f[fx], c->f[fl]);
                R.fcc(neg);
                const int32_t sign = neg ? -1 : 1;
                R.s32(v0, uint32_t(sign));
                R.fbits(0, uint32_t(sign));
                c->f[1] = FPU_CVT_S_W(sign);
                R.s32(v0, 0x46100000u);
                R.u64(v1, bitsOf(T.maxDepth));
                R.s32(v0, 0x00CB0000u);
                R.fbits(0, bitsOf(T.maxDepth));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                g.write<float>(kPointX, c->f[0]);
            };

            // ---- narrower
            {
                R.s32(v1, bitsOf(T.zScale[1]));
                R.fbits(2, bitsOf(T.zScale[0]));
                R.s32(v0, 0x00CB0000u);
                R.f(1, g.read<float>(kPointZ));
                R.fbits(0, bitsOf(T.zScale[1]));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                g.write<float>(kPointZ, c->f[0]);
            }
            R.ze32(a0, g.read<uint8_t>(p + 0x00u));
            PES6_CALL(fnPhaseOf, 0x974B94u);
            const uint32_t phase = uint32_t(R(v0) & 0xFFu);
            R.u64(v0, phase);
            R.u64(at, phase < 6u ? 1u : 0u);
            uint32_t label = 0;
            if (phase >= 6u)
                hit(D_PhaseOut);
            else
            {
                label = g.read<uint32_t>(kDefLinePhaseTable + 4u * phase);
                R.s32(v1, kDefLinePhaseTable);
                R.s32(v0, kDefLinePhaseTable + 4u * phase);
                R.s32(v0, label);
            }
            const uint32_t ball = g.read<uint32_t>(kBallPtr);
            bool toCommonTail = false; // 0x974C30 (the ball test) then the phase-1 block
            if (label == kDlPhase0)
            {
                hit(D_Phase0);
                R.u64(a0, R(s0));
                PES6_CALL(fnPhase0Test, 0x974BC8u);
                if (R(v0) != 0u)
                {
                    hit(D_Phase0Test);
                    R.s32(v1, kFrontX);
                    R.f(3, dir);
                    R.ze32(a0, side);
                    R.f(0, g.read<float>(kPointX));
                    R.u64(v0, uint64_t(side ^ 1u));
                    R.s32(v0, kFrontX + 4u * (side ^ 1u));
                    R.f(2, g.read<float>(kFrontX + 4u * (side ^ 1u)));
                    c->f[1] = FPU_MUL_S(c->f[3], c->f[0]);
                    c->f[0] = FPU_MUL_S(c->f[2], c->f[3]);
                    const bool deeper = FPU_C_OLT_S(c->f[1], c->f[0]);
                    R.fcc(deeper);
                    if (deeper)
                    {
                        hit(D_UpToFront);
                        R.s32(v0, 0x00CB0000u);
                        g.write<float>(kPointX, c->f[2]);
                    }
                }
                R.s32(v0, 0x00590000u);
                R.ze32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v0) == 0u)
                {
                    // 0x9750B0: nobody on the ball: toward his own z and the opponents' front man
                    hit(D_Loose);
                    R.s32(v0, 0x00CB0000u);
                    R.s32(v1, bitsOf(T.looseOwnZTenths));
                    R.f(13, g.read<float>(p + kZ));
                    R.fbits(14, bitsOf(T.looseOwnZTenths));
                    R.f(12, g.read<float>(kPointZ));
                    PES6_CALL(fnLerpTenths, 0x9750C0u);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                    const uint8_t team = g.read<uint8_t>(p + kTeam);
                    const uint8_t cover = g.read<uint8_t>(kCover + team);
                    const int64_t m = int64_t(int32_t(0x92492493u)) * int32_t(cover);
                    c->lo = uint64_t(int64_t(int32_t(m)));
                    c->hi = uint64_t(int64_t(int32_t(m >> 32)));
                    const int32_t tenths = T.looseFrontBase - int32_t(cover) / T.looseCoverDiv;
                    R.ze32(t0, cover);
                    R.s32(a3, uint32_t(cover) >> 31);
                    R.s32(a2, uint32_t(int32_t(c->hi) + int32_t(cover)) >> 0);
                    R.s32(a2, uint32_t(int32_t(R.u32(a2)) >> 3) + R.u32(a3));
                    R.s32(a1, uint32_t(tenths));
                    R.s32(v0, 0x00CB0000u);
                    R.s32(a0, (side ^ 1u) << 2);
                    R.s32(v1, kFrontX + 4u * (side ^ 1u));
                    R.fbits(0, uint32_t(tenths));
                    R.f(12, g.read<float>(kPointX));
                    R.f(13, g.read<float>(kFrontX + 4u * (side ^ 1u)));
                    c->f[14] = FPU_CVT_S_W(tenths);
                    PES6_CALL(fnLerpTenths, 0x975138u);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x975144u, 0x974C30u);
                }
                toCommonTail = true;
            }
            if (toCommonTail)
            {
                // 0x974C30: unless his side is near the ball spot, the other side near it brings him back to the ball
                const uint32_t ball2 = g.read<uint32_t>(kBallPtr);
                R.ze32(a0, side);
                R.s32(a2, ball2);
                R.s32(v1, uint32_t(side) << 2);
                R.s32(v0, kFocusZ + 4u * side);
                R.f(12, g.read<float>(ball2 + kBallX));
                R.f(13, g.read<float>(kFocusZ + 4u * side));
                R.s32(a1, uint32_t(T.ownNearRadius));
                PES6_CALL(fnNearSpot, 0x974C50u);
                R.u64(v0, R(v0) & 0xFFu);
                if (R(v0) != 0u)
                    hit(D_OwnNear);
                else
                {
                    const uint32_t ball3 = g.read<uint32_t>(kBallPtr);
                    R.ze32(v1, side);
                    R.s32(a2, ball3);
                    R.s32(a1, uint32_t(T.otherNearRadius));
                    R.s32(v1, uint32_t(side) << 2);
                    R.s32(v0, kFocusZ + 4u * side);
                    R.f(12, g.read<float>(ball3 + kBallX));
                    R.f(13, g.read<float>(kFocusZ + 4u * side));
                    R.u64(a0, (side ^ 1u) & 0xFFu);
                    PES6_CALL(fnNearSpot, 0x974C8Cu);
                    if (R(v0) != 0u)
                    {
                        hit(D_OtherNear);
                        const uint32_t ball4 = g.read<uint32_t>(kBallPtr);
                        R.s32(v1, ball4);
                        R.f(3, dir);
                        R.f(2, g.read<float>(ball4 + kBallX));
                        R.s32(v0, 0x00CB0000u);
                        R.f(0, g.read<float>(kPointX));
                        c->f[1] = FPU_MUL_S(c->f[3], c->f[0]);
                        c->f[0] = FPU_MUL_S(c->f[2], c->f[3]);
                        const bool behindBall = FPU_C_OLE_S(c->f[1], c->f[0]);
                        R.fcc(behindBall);
                        if (!behindBall)
                        {
                            hit(D_BackToBall);
                            g.write<float>(kPointX, c->f[2]);
                        }
                    }
                }
                label = kDlPhase1;
            }
            else if (label == kDlPhase1)
                hit(D_Phase1);
            if (label == kDlPhase1)
            {
                // 0x974CD0: z toward the focus, x toward his line
                R.s32(v0, 0x00CB0000u);
                if (!towardA(kFocusZ, T.focusZTenths[0], kPointZ, 0x974CF4u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                R.s32(v0, bitsOf(T.lineTenths[0]));
                if (!towardB(kLineX, T.lineTenths[0], kPointX, 0x974D28u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
            }
            else if (label == kDlPhase2 || label == kDlPhase3)
            {
                const bool p2 = label == kDlPhase2;
                hit(p2 ? D_Phase2 : D_Phase3);
                R.f(12, g.read<float>(kPointZ));
                if (!towardCentre(T.centreTenths[0], p2 ? 0x974D4Cu : 0x974E38u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                R.s32(v0, bitsOf(T.focusZTenths[1]));
                if (!towardB(kFocusZ, T.focusZTenths[1], kPointZ, p2 ? 0x974D80u : 0x974E6Cu))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                if (p2)
                {
                    R.s32(v0, bitsOf(T.lineTenths[0]));
                    if (!towardB(kLineX, T.lineTenths[0], kPointX, 0x974DB4u))
                        return Result::Resumed;
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    clampDepth9241(false);
                }
                else
                {
                    const uint8_t id = g.read<uint8_t>(p + 0x00u);
                    R.ze32(s1, id);
                    R.ze32(a0, side);
                    PES6_CALL(fnLastDefender, 0x974E80u);
                    R.u64(v0, R(v0) & 0xFFu);
                    const bool deepest = R(s1) == R(v0);
                    hit(deepest ? D_Deepest : D_NotDeepest);
                    R.s32(v0, 0x00CB0000u);
                    if (!towardA(kLineX, T.lineTenths[deepest ? 0 : 1], kPointX, deepest ? 0x974EB8u : 0x974EF0u))
                        return Result::Resumed;
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    R.s32(v0, 0x00CB0000u);
                    clampDepth9241(true);
                }
            }
            else if (label == kDlPhase4 || label == kDlPhase5)
            {
                const bool p4 = label == kDlPhase4;
                hit(p4 ? D_Phase4 : D_Phase5);
                R.f(12, g.read<float>(kPointZ));
                if (!towardCentre(T.centreTenths[1], p4 ? 0x974F7Cu : 0x97501Cu))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                if (p4)
                {
                    // x halfway to a spot behind the ball, then toward his line
                    g.write<float>(kPointZ, c->f[0]);
                    const uint32_t ball2 = g.read<uint32_t>(kBallPtr);
                    R.s32(v1, bitsOf(T.behindBall));
                    R.s32(a2, ball2);
                    R.s32(a1, 0x00590000u);
                    R.f(4, dir);
                    R.s32(a0, bitsOf(T.lineTenths[1]));
                    R.fbits(5, bitsOf(T.behindBall));
                    R.s32(a1, kLineX);
                    R.fbits(2, 0u);
                    R.s32(v1, 0x00CB0000u);
                    R.f(3, g.read<float>(ball2 + kBallX));
                    R.fbits(14, bitsOf(T.lineTenths[1]));
                    R.f(1, g.read<float>(kPointX));
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[3]));
                    c->f[2] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[5], c->f[4]));
                    c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                    R.s32(v0, 0x40000000u);
                    R.fbits(0, 0x40000000u);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    R.f(12, g.read<float>(kPointX));
                    R.ze32(v0, side);
                    R.s32(v0, uint32_t(side) << 2);
                    R.s32(v0, kLineX + 4u * side);
                    R.f(13, g.read<float>(kLineX + 4u * side));
                    PES6_CALL(fnLerpTenths, 0x974FF8u);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                }
                else
                {
                    const uint32_t breaks = g.read<uint32_t>(kBreakState);
                    R.s32(v1, breaks);
                    g.write<float>(kPointZ, c->f[0]);
                    R.ze32(a0, side);
                    R.u64(v0, uint64_t(side ^ 1u));
                    R.s32(v0, breaks + (side ^ 1u));
                    R.ze32(v0, g.read<uint8_t>(breaks + (side ^ 1u)));
                    if (R(v0) != 0u)
                        hit(D_BrokenThrough);
                    else
                    {
                        R.s32(v0, kLineX);
                        R.s32(v1, kLineX + 4u * side);
                        R.s32(v0, bitsOf(T.lineTenths[1]));
                        R.fbits(14, bitsOf(T.lineTenths[1]));
                        R.s32(v0, 0x00CB0000u);
                        R.f(12, g.read<float>(kPointX));
                        R.f(13, g.read<float>(kLineX + 4u * side));
                        PES6_CALL(fnLerpTenths, 0x975068u);
                        R.s32(v0, 0x00CB0000u);
                        g.write<float>(kPointX, c->f[0]);
                    }
                }
            }
            // 0x975078: the common touch, then never past halfway
            R.u64(a0, R(s0));
            PES6_CALL(fnAfterDefend, 0x975078u);
            R.s32(a0, 0x00CB0000u);
            R.s32(v1, 0x00CB0000u);
            R.f(2, g.read<float>(kPointX));
            R.f(1, dir);
            R.fbits(0, 0u);
            c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
            const bool ownHalf = FPU_C_OLE_S(c->f[1], c->f[0]);
            R.fcc(ownHalf);
            if (!ownHalf)
            {
                hit(D_PastHalfway);
                R.s32(v1, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
                PES6_BACK(0x975150u, 0x9750A8u);
            }
            return finish();
        }

        // =============================================================================================================
        // 0x977330 Pes6AiRole_MidfieldScreen (a0 = the player of the team without the ball; roles 17-24)
        //   k = 0x90B8B0(p, 1) (+0x1FD class 0..2). At the team level 0 / 1 (0x591EEE) z first 2/10 / 1/10 toward the
        //   ball's predicted z; x (30 - 6 x level) % toward his line 0x591E90[side]. By the team phase: 1 z 10 % toward
        //   the ball's predicted z, 2 15 %, 3 15 % then x 5/6, 4/5 z 2/10 toward the centre. Unless 0xCB5306 [?]: x
        //   halfway to his own x ((x + 2 his x) / 3 when tired, +0x5C != 0). Then he stays at least 2048 + 768 k
        //   ahead of his line and 1024 + 768 k ahead of the line height 0xCB530E[side] (he screens in front of the
        //   defence); with 0xCB52A2 [?] set, x 3/10 toward his line and z 1/10 toward the ball's predicted z.
        constexpr uint32_t kScreenPhaseTable = 0x00CAA010u; // game.ovl data: u32[6] by phase -> the case label
        constexpr uint32_t kMsNone = 0x977580u, kMsBall10 = 0x977494u, kMsBall15 = 0x9774CCu, kMsBall15Narrow = 0x977504u,
                           kMsCentre = 0x977560u;
        constexpr uint32_t kScreenFlag = 0x00CB5306u;   // u8: 0x905AE0's possession state [?]
        constexpr uint32_t kDropFlag = 0x00CB52A2u;     // u16 [?]
        constexpr uint32_t kLineHeight = 0x00CB530Eu;   // s16[2] by side: the defending line height (0x906220)
        constexpr uint32_t kFatigue = 0x5Cu;            // u8: the fatigue penalty (0x287650)
        enum ScreenPath : int
        {
            Q_K0, Q_K1, Q_K2, Q_Level0, Q_Level1, Q_LevelHigh, Q_PhaseOut, Q_Phase0, Q_Ball10, Q_Ball15, Q_Ball15Narrow,
            Q_Centre, Q_Flag, Q_Tired, Q_Fresh, Q_LineGap, Q_HeightGap, Q_Drop, Q_Count
        };
        const char *const kScreenNames[Q_Count] = {"k0", "k1", "k2", "level0", "level1", "levelHigh", "phaseOut",
                                                   "phase0", "ball10", "ball15", "ball15Narrow", "centre", "flag",
                                                   "tired", "fresh", "lineGap", "heightGap", "drop"};
        uint64_t g_screenHits[Q_Count];
        const Coverage g_screenCov{"0x977330 Pes6AiRole_MidfieldScreen", kScreenNames, g_screenHits, Q_Count};
        Result midfieldScreen(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::MidfieldScreenTuning &T = ai::midfieldScreenTuning();
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 6u; ++i) // (a phase target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kScreenPhaseTable + 4u * i);
                if (label != kMsNone && label != kMsBall10 && label != kMsBall15 && label != kMsBall15Narrow &&
                    label != kMsCentre)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_screenHits[path]; };
            // footprint: the prologue (frame of 48: ra, s1, s0 as quadwords)
            R.s32(spr, sp);
            R.s32(a1, 1u);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            R.u64(s1, R(a0));
            g.write128(sp + 0, g.reg128(s0));
            auto finish = [&]() -> Result { // 0x9776F0
                R.u64(ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 48u);
                c->branch_pc = 0x009777A4u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            const uint8_t side = g.read<uint8_t>(p + kSide), team = g.read<uint8_t>(p + kTeam);
            // z = lerp(z, the ball's predicted z, amount) by tenths (0x983610) or percent (0x9835C0)
            auto zTowardBall = [&](float amount, uint32_t fn, uint32_t site) -> bool {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint8_t ahead = g.read<uint8_t>(kPredictZAhead);
                R.s32(a0, ball);
                R.ze32(v1, ahead);
                R.fbits(14, bitsOf(amount));
                R.f(12, g.read<float>(kPointZ));
                R.s32(v0, ball + (uint32_t(ahead) << 2));
                R.f(13, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathZ));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fn, site);
            };

            // ---- k
            PES6_CALL(fnArrowClass, 0x977344u);
            {
                const uint32_t cls = uint32_t(R(v0) & 0xFFu);
                R.u64(v1, cls);
                R.s32(v0, 2u);
                const int idx = cls == 2u ? 2 : cls == 0u ? 0 : 1;
                hit(idx == 0 ? Q_K0 : idx == 1 ? Q_K1 : Q_K2);
                R.u64(s0, uint64_t(int64_t(T.classK[idx])));
            }
            // ---- the level: z toward the ball first
            const uint8_t level = g.read<uint8_t>(kTeamLevel + team);
            R.ze32(a0, team);
            R.s32(v1, kTeamLevel + team);
            R.s32(v0, 1u);
            R.ze32(v1, level);
            if (level <= 1u)
            {
                hit(level == 0u ? Q_Level0 : Q_Level1);
                if (!zTowardBall(T.levelBallZTenths[level], fnLerpTenths, level == 0u ? 0x9773BCu : 0x9773F4u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
            }
            else
                hit(Q_LevelHigh);
            // x toward his line by (30 - 6 x level) %
            {
                const uint8_t level2 = g.read<uint8_t>(kTeamLevel + team);
                const int32_t percent = T.linePercentBase - T.linePercentPerLevel * int32_t(level2);
                R.f(12, g.read<float>(kPointX));
                R.ze32(a3, team);
                R.s32(a2, kTeamLevel);
                R.ze32(a0, side);
                R.s32(v1, kLineX);
                R.s32(a1, uint32_t(T.linePercentBase));
                R.ze32(a2, level2);
                R.f(13, g.read<float>(kLineX + 4u * side));
                R.s32(v0, uint32_t(percent));
                R.fbits(0, uint32_t(percent));
                c->f[14] = FPU_CVT_S_W(percent);
                PES6_CALL(fnLerpPercent, 0x977450u);
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
            }
            // ---- by the phase
            R.ze32(a0, g.read<uint8_t>(p + 0x00u));
            PES6_CALL(fnPhaseOf, 0x977460u);
            {
                const uint32_t phase = uint32_t(R(v0) & 0xFFu);
                R.u64(v1, phase);
                R.u64(at, phase < 6u ? 1u : 0u);
                uint32_t label = kMsNone;
                if (phase >= 6u)
                    hit(Q_PhaseOut);
                else
                {
                    label = g.read<uint32_t>(kScreenPhaseTable + 4u * phase);
                    R.s32(a0, kScreenPhaseTable);
                    R.s32(v1, kScreenPhaseTable + 4u * phase);
                    R.s32(v1, label);
                    if (label == kMsNone)
                        hit(Q_Phase0);
                }
                if (label == kMsBall10 || label == kMsBall15 || label == kMsBall15Narrow)
                {
                    const int which = label == kMsBall10 ? 0 : 1;
                    hit(label == kMsBall10 ? Q_Ball10 : label == kMsBall15 ? Q_Ball15 : Q_Ball15Narrow);
                    if (!zTowardBall(T.phaseBallZPercent[which], fnLerpPercent,
                                     label == kMsBall10 ? 0x9774B8u : label == kMsBall15 ? 0x9774F0u : 0x977528u))
                        return Result::Resumed;
                    if (label == kMsBall15Narrow)
                    {
                        R.s32(v1, bitsOf(T.narrowZScale[0]));
                        R.s32(a0, bitsOf(T.narrowZScale[1]));
                        R.fbits(2, bitsOf(T.narrowZScale[0]));
                        R.fbits(1, bitsOf(T.narrowZScale[1]));
                        c->f[0] = FPU_MUL_S(c->f[2], c->f[0]);
                        c->f[0] = g.fdiv(c->f[0], c->f[1]);
                    }
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                }
                else if (label == kMsCentre)
                {
                    hit(Q_Centre);
                    R.s32(v0, bitsOf(T.centreTenths));
                    R.fbits(14, bitsOf(T.centreTenths));
                    R.fbits(13, 0u);
                    R.s32(v0, 0x00CB0000u);
                    R.f(12, g.read<float>(kPointZ));
                    PES6_CALL(fnLerpTenths, 0x977570u);
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                }
            }
            // ---- 0x977580: toward his own x
            R.s32(v1, 0x00CB0000u);
            R.ze32(v1, g.read<uint8_t>(kScreenFlag));
            if (R(v1) != 0u)
                hit(Q_Flag);
            else
            {
                const uint8_t tired = g.read<uint8_t>(p + kFatigue);
                R.ze32(v1, tired);
                if (tired != 0u)
                {
                    hit(Q_Tired);
                    R.fbits(3, 0x40000000u); // 2
                    R.f(4, g.read<float>(p + kX));
                    R.f(2, g.read<float>(kPointX));
                    R.fbits(1, 0u);
                    R.s32(v1, 0x40400000u);
                    R.fbits(0, 0x40400000u); // 3
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[2]));
                    c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[4]));
                    R.s32(v1, 0x00CB0000u);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    g.write<float>(kPointX, c->f[0]);
                }
                else
                {
                    hit(Q_Fresh);
                    R.s32(v1, 0x00CB0000u);
                    R.f(1, g.read<float>(kPointX));
                    R.f(2, g.read<float>(p + kX));
                    R.s32(v1, 0x40000000u);
                    c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                    R.fbits(0, 0x40000000u);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                }
            }
            // ---- 0x977608: at least 2048 + 768 k ahead of his line
            const int32_t extra = int32_t(uint32_t(R(s0) & 0xFFu)) * T.gapPerK;
            {
                R.f(5, dir);
                R.u64(a0, R(s0) & 0xFFu);
                R.ze32(a2, side);
                R.fbits(2, 0u);
                R.s32(a1, kLineX);
                R.s32(a3, uint32_t(extra));
                R.s32(a0, bitsOf(T.lineGap));
                R.f(0, g.read<float>(kPointX));
                R.fbits(1, bitsOf(T.lineGap));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[1]));
                R.fbits(1, uint32_t(extra));
                R.s32(v1, kLineX + 4u * side);
                R.f(4, g.read<float>(kLineX + 4u * side));
                c->f[1] = FPU_CVT_S_W(extra);
                c->f[3] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[5]));
                c->f[0] = FPU_MUL_S(c->f[5], c->f[0]);
                c->f[1] = FPU_ADD_S(c->f[3], c->f[1]);
                const bool tooDeep = FPU_C_OLT_S(c->f[0], c->f[1]);
                R.fcc(tooDeep);
                if (tooDeep)
                {
                    hit(Q_LineGap);
                    const int32_t gap = extra + int32_t(T.lineGap);
                    R.s32(v1, uint32_t(gap));
                    R.fbits(0, uint32_t(gap));
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[4]));
                    c->f[0] = FPU_CVT_S_W(gap);
                    R.s32(v1, 0x00CB0000u);
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[5], c->f[0]));
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x97770Cu, 0x977674u);
                }
            }
            // ---- 0x977674: at least 1024 + 768 k ahead of the line height
            {
                R.s32(a1, kLineHeight);
                R.f(5, dir);
                R.s32(a0, bitsOf(T.heightGap));
                R.ze32(a2, side);
                R.fbits(1, bitsOf(T.heightGap));
                R.fbits(2, 0u);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[1]));
                R.f(0, g.read<float>(kPointX));
                R.fbits(1, uint32_t(extra));
                c->f[1] = FPU_CVT_S_W(extra);
                const int16_t height = g.read<int16_t>(kLineHeight + 2u * side);
                R.s32(v1, uint32_t(int32_t(height)));
                c->f[0] = FPU_MUL_S(c->f[5], c->f[0]);
                R.fbits(3, uint32_t(int32_t(height)));
                c->f[4] = FPU_CVT_S_W(int32_t(height));
                c->f[3] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[5]));
                c->f[1] = FPU_ADD_S(c->f[3], c->f[1]);
                const bool tooDeep = FPU_C_OLT_S(c->f[0], c->f[1]);
                R.fcc(tooDeep);
                if (tooDeep)
                {
                    hit(Q_HeightGap);
                    const int32_t gap = extra + int32_t(T.heightGap);
                    R.s32(v1, uint32_t(gap));
                    R.fbits(0, uint32_t(gap));
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[4]));
                    c->f[0] = FPU_CVT_S_W(gap);
                    R.s32(v1, 0x00CB0000u);
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[5], c->f[0]));
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x977728u, 0x9776E0u);
                }
            }
            // ---- 0x9776E0: with 0xCB52A2 he drops toward his line and shifts with the ball
            R.s32(v1, 0x00CB0000u);
            R.ze32(v1, g.read<uint16_t>(kDropFlag));
            if (R(v1) != 0u)
            {
                hit(Q_Drop);
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointX));
                R.s32(a0, kLineX);
                R.ze32(a1, side);
                R.s32(v1, bitsOf(T.dropLineTenths));
                R.fbits(14, bitsOf(T.dropLineTenths));
                R.s32(v0, kLineX + 4u * side);
                R.f(13, g.read<float>(kLineX + 4u * side));
                PES6_CALL(fnLerpTenths, 0x977754u);
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
                if (!zTowardBall(T.dropBallZTenths, fnLerpTenths, 0x977788u))
                    return Result::Resumed;
                R.s32(v1, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                PES6_BACK(0x977794u, 0x9776F0u);
            }
            return finish();
        }

        // =============================================================================================================
        // 0x976280 Pes6AiRole_ForwardOutlet (a0 = the player of the team without the ball; role 0 and the roles
        //   outside the table 0..28, i.e. the forwards 29-40)
        //   x (12 - 3 x level) % toward his line 0x591E90[side] (less at the attacking levels); no arrow (0x90B990
        //   class 0): z 10 % toward the ball's predicted z and x 1/10 toward his line; else z 5 % toward it. He stays
        //   at least 1024 behind the opponents' line 0x591E90[other side] (onside, ready for the counter). Unless
        //   0xCB5306 [?]: x halfway to his own x ((x + 2 his x) / 3 when tired) and z 2/10 toward the ball's z.
        enum OutletPath : int
        {
            O_NoArrow, O_Arrow, O_Offside, O_Flag, O_Tired, O_Fresh, O_Count
        };
        const char *const kOutletNames[O_Count] = {"noArrow", "arrow", "offside", "flag", "tired", "fresh"};
        uint64_t g_outletHits[O_Count];
        const Coverage g_outletCov{"0x976280 Pes6AiRole_ForwardOutlet", kOutletNames, g_outletHits, O_Count};
        Result forwardOutlet(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::ForwardOutletTuning &T = ai::forwardOutletTuning();
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            auto hit = [](int path) { ++g_outletHits[path]; };
            // footprint: the prologue (frame of 32: ra, s0 as a quadword)
            R.s32(spr, sp);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            auto finish = [&]() -> Result { // 0x9764FC
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x00976504u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            const uint8_t side = g.read<uint8_t>(p + kSide), team = g.read<uint8_t>(p + kTeam);
            auto zTowardBall = [&](float amount, uint32_t fn, uint32_t site, bool setF14) -> bool {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint8_t ahead = g.read<uint8_t>(kPredictZAhead);
                R.s32(a0, ball);
                R.ze32(v1, ahead);
                if (setF14)
                    R.fbits(14, bitsOf(amount));
                R.f(12, g.read<float>(kPointZ));
                R.s32(v0, ball + (uint32_t(ahead) << 2));
                R.f(13, g.read<float>(ball + (uint32_t(ahead) << 2) + kBallPathZ));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fn, site);
            };
            auto xTowardLine = [&](uint32_t fn, uint32_t site) -> bool { // f14 set by the caller
                R.ze32(a0, side);
                R.f(12, g.read<float>(kPointX));
                R.s32(v1, kLineX);
                R.s32(v0, kLineX + 4u * side);
                R.f(13, g.read<float>(kLineX + 4u * side));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fn, site);
            };

            // ---- x toward his line by the level
            {
                const uint8_t level = g.read<uint8_t>(kTeamLevel + team);
                const uint32_t percent = uint32_t(T.linePercentBase - T.linePercentPerLevel * int32_t(level)) & 0xFFu;
                R.s32(v1, uint32_t(level) * 3u);
                R.ze32(a0, level);
                R.u64(v0, percent);
                R.fbits(0, percent);
                c->f[14] = FPU_CVT_S_W(int32_t(percent));
                if (!xTowardLine(fnLerpPercent, 0x976304u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                R.u64(a0, R(s0));
                g.write<float>(kPointX, c->f[0]);
            }
            PES6_CALL(fnSupportClass, 0x976314u);
            {
                const uint32_t cls = uint32_t(R(v0) & 0xFFu);
                R.u64(v1, cls);
                R.s32(v0, 1u);
                if (cls == 0u)
                {
                    hit(O_NoArrow);
                    R.s32(v0, bitsOf(T.ballZPercent[0]));
                    if (!zTowardBall(T.ballZPercent[0], fnLerpPercent, 0x976360u, true))
                        return Result::Resumed;
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                    R.s32(v0, bitsOf(T.noArrowLineTenths));
                    R.fbits(14, bitsOf(T.noArrowLineTenths));
                    if (!xTowardLine(fnLerpTenths, 0x976394u))
                        return Result::Resumed;
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                }
                else
                {
                    hit(O_Arrow);
                    R.s32(v0, bitsOf(T.ballZPercent[1]));
                    if (!zTowardBall(T.ballZPercent[1], fnLerpPercent, 0x9763CCu, true))
                        return Result::Resumed;
                    R.s32(v1, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                }
            }
            // ---- 0x9763DC: at least onsideGap behind the opponents' line
            {
                R.f(5, dir);
                R.s32(a0, bitsOf(T.onsideGap));
                R.ze32(a2, side);
                R.s32(a1, kLineX);
                R.fbits(2, bitsOf(T.onsideGap));
                R.fbits(0, 0u);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[2]));
                R.f(1, g.read<float>(kPointX));
                R.s32(v1, kLineX + 4u * (side ^ 1u));
                R.f(4, g.read<float>(kLineX + 4u * (side ^ 1u)));
                c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[5]));
                c->f[3] = FPU_MUL_S(c->f[4], c->f[5]);
                const bool past = FPU_C_OLT_S(c->f[3], c->f[1]);
                R.fcc(past);
                if (past)
                {
                    hit(O_Offside);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[4]));
                    R.s32(v1, 0x00CB0000u);
                    c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[5]));
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x9764F4u, 0x976430u);
                }
            }
            // ---- 0x976430: toward his own x and the ball's z
            R.s32(v1, 0x00CB0000u);
            R.ze32(v1, g.read<uint8_t>(kScreenFlag));
            if (R(v1) != 0u)
            {
                hit(O_Flag);
                return finish();
            }
            const uint8_t tired = g.read<uint8_t>(p + kFatigue);
            R.ze32(v0, tired);
            R.s32(v0, 0x40000000u);
            R.fbits(14, 0x40000000u); // 2 (also the z lerp's tenths below)
            if (tired != 0u)
            {
                hit(O_Tired);
                R.f(3, g.read<float>(p + kX));
                R.f(2, g.read<float>(kPointX));
                R.fbits(1, 0u);
                R.s32(v0, 0x40400000u);
                R.fbits(0, 0x40400000u); // 3
                FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[2]));
                c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[14], c->f[3]));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
            }
            else
            {
                hit(O_Fresh);
                R.f(1, g.read<float>(p + kX));
                R.f(0, g.read<float>(kPointX));
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                c->f[0] = g.fdiv(c->f[0], c->f[14]);
            }
            R.s32(v0, 0x00CB0000u);
            g.write<float>(kPointX, c->f[0]);
            if (!zTowardBall(2.0f, fnLerpTenths, 0x9764D0u, false))
                return Result::Resumed;
            R.s32(v1, 0x00CB0000u);
            g.write<float>(kPointZ, c->f[0]);
            return finish();
        }

        // =============================================================================================================
        // 0x974510 Pes6AiRole_FullBackCover (a0 = the player of the team without the ball; roles 8-9 and 15-16: the
        //   full-backs and wing-backs)
        //   By his team phase (the same frame as 0x974B50, the line points a little higher):
        //   0: as 0x974B50's phase 0 (up to the opponents' front man under 0x98F6C0; nobody on the ball: z 2/10 toward
        //      his z, x (7 - cover / 14) tenths toward that man; the 0x990750 tests bring a point ahead of the ball back
        //      to it), then as 1;
        //   1: z 1/10 toward the centre and 1/10 toward the focus z; x 4/10 toward his line + dir x 512;
        //   2: z 1/10 toward the centre and 2/10 toward the focus; x 3/10 toward line + dir x 512;
        //   3: z 2/10 and 2/10; x 3/10 toward line + dir x 1024 for the side's deepest man (0x914930), else + 512;
        //      |x| at most 9241;
        //   4: z 4/10 toward the centre; x 5/10 toward his line;
        //   5: the same, then the deepest man x += dir x 1024.
        //   Then roles 15/16 (the wing-backs) with dir x x below -9241: x 5/10 toward -9241 (sic, not by the goal
        //   direction); and 0x975170 (p) [?].
        constexpr uint32_t kCoverPhaseTable = 0x00CA9F30u; // game.ovl data: u32[6] by phase -> the case label
        constexpr uint32_t kFcPhase[6] = {0x974558u, 0x974660u, 0x974708u, 0x9747B0u, 0x97492Cu, 0x974984u};
        enum CoverPath : int
        {
            C_PhaseOut, C_Phase0, C_Phase0Test, C_UpToFront, C_Loose, C_OwnNear, C_OtherNear, C_BackToBall, C_Phase1,
            C_Phase2, C_Phase3, C_Deepest, C_NotDeepest, C_ClampDepth, C_Phase4, C_Phase5, C_Deepest5, C_WingBack,
            C_WingBackDeep, C_Count
        };
        const char *const kCoverNames[C_Count] = {"phaseOut", "phase0", "phase0Test", "upToFront", "loose", "ownNear",
                                                  "otherNear", "backToBall", "phase1", "phase2", "phase3", "deepest",
                                                  "notDeepest", "clampDepth", "phase4", "phase5", "deepest5",
                                                  "wingBack", "wingBackDeep"};
        uint64_t g_coverHits[C_Count];
        const Coverage g_coverCov{"0x974510 Pes6AiRole_FullBackCover", kCoverNames, g_coverHits, C_Count};
        Result fullBackCover(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::FullBackCoverTuning &T = ai::fullBackCoverTuning();
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            for (uint32_t i = 0; i < 6u; ++i) // (a phase target the recompiled switch does not know: the original runs)
                if (g.read<uint32_t>(kCoverPhaseTable + 4u * i) != kFcPhase[i])
                    return Result::Declined;
            auto hit = [](int path) { ++g_coverHits[path]; };
            // footprint: the prologue (frame of 48: ra, s1, s0 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            auto finish = [&]() -> Result { // 0x974A94
                R.u64(ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 48u);
                c->branch_pc = 0x00974B40u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const float dir = g.read<float>(kPointDir);
            const uint8_t side = g.read<uint8_t>(p + kSide);
            auto towardB = [&](uint32_t table, float tenths, uint32_t point, uint32_t site) -> bool { // v1 = table
                R.s32(v1, table);
                R.fbits(14, bitsOf(tenths));
                R.ze32(a0, side);
                R.f(12, g.read<float>(point));
                R.s32(v0, table + 4u * side);
                R.f(13, g.read<float>(table + 4u * side));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpTenths, site);
            };
            auto towardCentre = [&](float tenths, uint32_t site) -> bool { // z toward 0
                R.s32(v0, bitsOf(tenths));
                R.fbits(14, bitsOf(tenths));
                R.fbits(13, 0u);
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointZ));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpTenths, site);
            };
            // x toward his line + dir x ahead (adda.s 0 + line, madd.s ahead x dir)
            auto towardLineAhead = [&](float ahead, float tenths, uint32_t site) -> bool {
                R.f(2, dir);
                R.ze32(a0, side);
                R.fbits(3, bitsOf(ahead));
                R.fbits(0, 0u);
                R.s32(v1, kLineX);
                R.fbits(14, bitsOf(tenths));
                R.f(12, g.read<float>(kPointX));
                R.s32(v0, kLineX + 4u * side);
                R.f(1, g.read<float>(kLineX + 4u * side));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                c->f[13] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnLerpTenths, site);
            };
            // the z blocks of phases 1-3: toward the centre, then toward the focus z
            auto zBlock = [&](float centre, float focus, uint32_t site, uint32_t site2) -> bool {
                if (!towardCentre(centre, site))
                    return false;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                R.s32(v0, bitsOf(focus));
                if (!towardB(kFocusZ, focus, kPointZ, site2))
                    return false;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                return true;
            };

            R.ze32(a0, g.read<uint8_t>(p + 0x00u));
            PES6_CALL(fnPhaseOf, 0x974524u);
            const uint32_t phase = uint32_t(R(v0) & 0xFFu);
            R.u64(v0, phase);
            R.u64(at, phase < 6u ? 1u : 0u);
            int which = -1;
            if (phase >= 6u)
                hit(C_PhaseOut);
            else
            {
                const uint32_t label = g.read<uint32_t>(kCoverPhaseTable + 4u * phase);
                R.s32(v1, kCoverPhaseTable);
                R.s32(v0, kCoverPhaseTable + 4u * phase);
                R.s32(v0, label);
                which = int(phase);
            }
            if (which == 0)
            {
                // ---- phase 0 (as 0x974B50's)
                hit(C_Phase0);
                R.u64(a0, R(s0));
                PES6_CALL(fnPhase0Test, 0x974558u);
                if (R(v0) != 0u)
                {
                    hit(C_Phase0Test);
                    R.s32(v1, kFrontX);
                    R.f(3, dir);
                    R.ze32(a0, side);
                    R.f(0, g.read<float>(kPointX));
                    R.u64(v0, uint64_t(side ^ 1u));
                    R.s32(v0, kFrontX + 4u * (side ^ 1u));
                    R.f(2, g.read<float>(kFrontX + 4u * (side ^ 1u)));
                    c->f[1] = FPU_MUL_S(c->f[3], c->f[0]);
                    c->f[0] = FPU_MUL_S(c->f[2], c->f[3]);
                    const bool deeper = FPU_C_OLT_S(c->f[1], c->f[0]);
                    R.fcc(deeper);
                    if (deeper)
                    {
                        hit(C_UpToFront);
                        R.s32(v0, 0x00CB0000u);
                        g.write<float>(kPointX, c->f[2]);
                    }
                }
                R.s32(v0, 0x00590000u);
                R.ze32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v0) == 0u)
                {
                    // 0x974A9C: nobody on the ball
                    hit(C_Loose);
                    R.s32(v0, 0x00CB0000u);
                    R.s32(v1, bitsOf(T.looseOwnZTenths));
                    R.f(13, g.read<float>(p + kZ));
                    R.fbits(14, bitsOf(T.looseOwnZTenths));
                    R.f(12, g.read<float>(kPointZ));
                    PES6_CALL(fnLerpTenths, 0x974AACu);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointZ, c->f[0]);
                    const uint8_t team = g.read<uint8_t>(p + kTeam);
                    const uint8_t cover = g.read<uint8_t>(kCover + team);
                    const int64_t m = int64_t(int32_t(0x92492493u)) * int32_t(cover);
                    c->lo = uint64_t(int64_t(int32_t(m)));
                    c->hi = uint64_t(int64_t(int32_t(m >> 32)));
                    const int32_t tenths = T.looseFrontBase - int32_t(cover) / T.looseCoverDiv;
                    R.ze32(t0, cover);
                    R.s32(a3, uint32_t(cover) >> 31);
                    R.s32(a2, uint32_t(int32_t(c->hi) + int32_t(cover)));
                    R.s32(a2, uint32_t(int32_t(R.u32(a2)) >> 3) + R.u32(a3));
                    R.s32(a1, uint32_t(tenths));
                    R.s32(v0, 0x00CB0000u);
                    R.s32(a0, (side ^ 1u) << 2);
                    R.s32(v1, kFrontX + 4u * (side ^ 1u));
                    R.fbits(0, uint32_t(tenths));
                    R.f(12, g.read<float>(kPointX));
                    R.f(13, g.read<float>(kFrontX + 4u * (side ^ 1u)));
                    c->f[14] = FPU_CVT_S_W(tenths);
                    PES6_CALL(fnLerpTenths, 0x974B24u);
                    R.s32(v0, 0x00CB0000u);
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x974B30u, 0x9745C0u);
                }
                // 0x9745C0: the two 0x990750 tests
                const uint32_t ball2 = g.read<uint32_t>(kBallPtr);
                R.ze32(a0, side);
                R.s32(a2, ball2);
                R.s32(v1, uint32_t(side) << 2);
                R.s32(v0, kFocusZ + 4u * side);
                R.f(12, g.read<float>(ball2 + kBallX));
                R.f(13, g.read<float>(kFocusZ + 4u * side));
                R.s32(a1, uint32_t(T.ownNearRadius));
                PES6_CALL(fnNearSpot, 0x9745E0u);
                R.u64(v0, R(v0) & 0xFFu);
                if (R(v0) != 0u)
                    hit(C_OwnNear);
                else
                {
                    const uint32_t ball3 = g.read<uint32_t>(kBallPtr);
                    R.ze32(v1, side);
                    R.s32(a2, ball3);
                    R.s32(a1, uint32_t(T.otherNearRadius));
                    R.s32(v1, uint32_t(side) << 2);
                    R.s32(v0, kFocusZ + 4u * side);
                    R.f(12, g.read<float>(ball3 + kBallX));
                    R.f(13, g.read<float>(kFocusZ + 4u * side));
                    R.u64(a0, (side ^ 1u) & 0xFFu);
                    PES6_CALL(fnNearSpot, 0x97461Cu);
                    if (R(v0) != 0u)
                    {
                        hit(C_OtherNear);
                        const uint32_t ball4 = g.read<uint32_t>(kBallPtr);
                        R.s32(v1, ball4);
                        R.f(3, dir);
                        R.f(2, g.read<float>(ball4 + kBallX));
                        R.s32(v0, 0x00CB0000u);
                        R.f(0, g.read<float>(kPointX));
                        c->f[1] = FPU_MUL_S(c->f[3], c->f[0]);
                        c->f[0] = FPU_MUL_S(c->f[2], c->f[3]);
                        const bool behindBall = FPU_C_OLE_S(c->f[1], c->f[0]);
                        R.fcc(behindBall);
                        if (!behindBall)
                        {
                            hit(C_BackToBall);
                            g.write<float>(kPointX, c->f[2]);
                        }
                    }
                }
                which = 1;
            }
            else if (which == 1)
                hit(C_Phase1);
            if (which == 1 || which == 2)
            {
                // ---- phases 1/2 (0x974660 / 0x974708)
                if (which == 2)
                    hit(C_Phase2);
                const bool p1 = which == 1;
                if (!zBlock(T.centreTenths[0], T.focusZTenths[p1 ? 0 : 1], p1 ? 0x974670u : 0x974718u,
                            p1 ? 0x9746A4u : 0x97474Cu))
                    return Result::Resumed;
                if (!towardLineAhead(T.lineAhead[0], T.lineTenths[p1 ? 0 : 1], p1 ? 0x9746F4u : 0x97479Cu))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
            }
            else if (which == 3)
            {
                // ---- phase 3 (0x9747B0)
                hit(C_Phase3);
                if (!zBlock(T.centreTenths[1], T.focusZTenths[1], 0x9747C0u, 0x9747F4u))
                    return Result::Resumed;
                R.ze32(s1, g.read<uint8_t>(p + 0x00u));
                R.ze32(a0, side);
                PES6_CALL(fnLastDefender, 0x974808u);
                R.u64(v0, R(v0) & 0xFFu);
                const bool deepest = R(s1) == R(v0);
                hit(deepest ? C_Deepest : C_NotDeepest);
                if (!towardLineAhead(T.lineAhead[deepest ? 1 : 0], T.lineTenths[1], deepest ? 0x97485Cu : 0x9748B0u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
                // |x| at most maxDepth (x in f1, the limit in f0)
                const float x = g.read<float>(kPointX);
                R.f(1, x);
                c->f[2] = FPU_ABS_S(x);
                R.s32(v0, 0x46100000u);
                R.u64(v0, bitsOf(T.maxDepth));
                R.fbits(0, bitsOf(T.maxDepth));
                const bool within = FPU_C_OLE_S(c->f[2], c->f[0]);
                R.fcc(within);
                if (!within)
                {
                    hit(C_ClampDepth);
                    R.fbits(0, 0u);
                    const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                    R.fcc(neg);
                    const int32_t sign = neg ? -1 : 1;
                    R.s32(v0, uint32_t(sign));
                    R.fbits(0, uint32_t(sign));
                    c->f[1] = FPU_CVT_S_W(sign);
                    R.s32(v0, 0x46100000u);
                    R.u64(v1, bitsOf(T.maxDepth));
                    R.s32(v0, 0x00CB0000u);
                    R.fbits(0, bitsOf(T.maxDepth));
                    c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                    g.write<float>(kPointX, c->f[0]);
                }
            }
            else if (which == 4 || which == 5)
            {
                // ---- phases 4/5 (0x97492C / 0x974984)
                const bool p4 = which == 4;
                hit(p4 ? C_Phase4 : C_Phase5);
                if (!towardCentre(T.centreTenths[2], p4 ? 0x97493Cu : 0x974994u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointZ, c->f[0]);
                R.s32(v0, bitsOf(T.lineTenths[2]));
                if (!towardB(kLineX, T.lineTenths[2], kPointX, p4 ? 0x974970u : 0x9749C8u))
                    return Result::Resumed;
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[0]);
                if (!p4)
                {
                    R.ze32(s1, g.read<uint8_t>(p + 0x00u));
                    R.ze32(a0, side);
                    PES6_CALL(fnLastDefender, 0x9749DCu);
                    R.u64(v0, R(v0) & 0xFFu);
                    if (R(s1) == R(v0))
                    {
                        hit(C_Deepest5);
                        R.fbits(3, bitsOf(T.lineAhead[1]));
                        R.f(2, dir);
                        R.s32(v1, 0x00CB0000u);
                        R.f(1, g.read<float>(kPointX));
                        R.fbits(0, 0u);
                        R.s32(v0, 0x00CB0000u);
                        FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                        g.write<float>(kPointX, c->f[0]);
                    }
                }
            }
            // ---- 0x974A1C: the wing-backs deep in their half; then 0x975170
            {
                const uint8_t role = g.read<uint8_t>(p + kRole);
                R.ze32(v1, role);
                R.s32(v0, 16u);
                if (role != 16u)
                    R.s32(v0, 15u);
                if (role == T.wingBackRoles[0] || role == T.wingBackRoles[1])
                {
                    hit(C_WingBack);
                    R.s32(v1, 0x00CB0000u);
                    R.f(12, g.read<float>(kPointX));
                    R.f(0, dir);
                    R.s32(v1, 0xC6100000u);
                    c->f[0] = FPU_MUL_S(c->f[12], c->f[0]);
                    const float deep = FPU_NEG_S(T.wingBackDeep);
                    R.u64(v0, uint64_t(int64_t(int32_t(bitsOf(deep)))));
                    R.fbits(13, bitsOf(deep));
                    const bool tooDeep = FPU_C_OLT_S(c->f[0], c->f[13]);
                    R.fcc(tooDeep);
                    if (tooDeep)
                    {
                        hit(C_WingBackDeep);
                        R.s32(v0, bitsOf(T.wingBackTenths));
                        R.fbits(14, bitsOf(T.wingBackTenths));
                        PES6_CALL(fnLerpTenths, 0x974A78u);
                        R.s32(v0, 0x00CB0000u);
                        g.write<float>(kPointX, c->f[0]);
                    }
                }
                R.u64(a0, R(s0));
                PES6_CALL(fnAfterDefend, 0x974A8Cu);
            }
            return finish();
        }

        // =============================================================================================================
        // 0x9842D0 Pes6AiRole_RunToPoint (a0 = the player, f12/f13 = the point x/z): only for a CPU-run player (+0x16 =
        //   7). The aim +0x6C/+0x70 = the point plus his own jitter (+0x1CE/+0x1D0, s16), z within +-8217 (the touch
        //   lines), x within +-13337 out of play, in play +-12441 with the ball in his attacking zone (0x98F4A0) else
        //   +-12953. Then 0x9B33A0(p, aim x, aim z) [?: the distance / angle to the aim] = d; standing (+0x18 = 4, speed
        //   +0x1C = 0) with d < 0x10000 and not on his decision's own stride (0x9142F0): a new jitter (rand(5) x 256 -
        //   512 for x and z). Unless 0xC26720 (p) [?]: 0x908560(p, d) [?], in play 0x907D30(p, d) [?] -> the run button
        //   bit 0x800 of +0xB0, and 0x914A70(p, 22, aim x, aim z) [?: the movement order].
        constexpr uint32_t kControl = 0x16u, kActionClass = 0x18u, kSpeed = 0x1Cu, kAimX = 0x6Cu, kAimZ = 0x70u;
        constexpr uint32_t kButtons = 0xB0u, kJitterX = 0x1CEu, kJitterZ = 0x1D0u;
        constexpr uint32_t fnAimMeasure = 0x9B33A0u;    // (p, x, z) [?]
        constexpr uint32_t fnOwnStride = 0x9142F0u;     // (p): his decision's own turn
        constexpr uint32_t fnRandom = 0xBBB8C0u;        // (n): 0 .. n-1
        constexpr uint32_t fnRunVeto = 0xC26720u;       // (p) [?]
        constexpr uint32_t fnRunPrepare = 0x908560u;    // (p, d) [?]
        constexpr uint32_t fnRunSprint = 0x907D30u;     // (p, d): press the run button [?]
        constexpr uint32_t fnMoveOrder = 0x914A70u;     // (p, 22, f12, f13) [?]
        enum RunToPath : int
        {
            T_NotCpu, T_ClampZ, T_DeadBall, T_ClampDead, T_Zone, T_ClampZone, T_Open, T_ClampOpen, T_NewJitter,
            T_Veto, T_Sprint, T_Order, T_Count
        };
        const char *const kRunToNames[T_Count] = {"notCpu", "clampZ", "deadBall", "clampDead", "zone", "clampZone",
                                                  "open", "clampOpen", "newJitter", "veto", "sprint", "order"};
        uint64_t g_runToHits[T_Count];
        const Coverage g_runToCov{"0x9842D0 Pes6AiRole_RunToPoint", kRunToNames, g_runToHits, T_Count};
        Result runToPoint(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::RunToTuning &T = ai::runToTuning();
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            auto hit = [](int path) { ++g_runToHits[path]; };
            // footprint: the prologue (frame of 48: ra, s1, s0 as quadwords)
            R.s32(spr, sp);
            R.s32(v1, 7u);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s1, R(a0));
            auto finish = [&]() -> Result { // 0x9845E8
                R.u64(ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 48u);
                c->branch_pc = 0x009845F4u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // |aim| at most `limit` (the clamp keeps the sign)
            auto clampAim = [&](uint32_t field, float limit) -> bool {
                R.f(1, g.read<float>(p + field));
                c->f[2] = FPU_ABS_S(c->f[1]);
                R.s32(v0, bitsOf(limit) & 0xFFFF0000u);
                R.u64(v0, bitsOf(limit));
                R.fbits(0, bitsOf(limit));
                const bool within = FPU_C_OLE_S(c->f[2], c->f[0]);
                R.fcc(within);
                if (within)
                    return false;
                R.fbits(0, 0u);
                const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(neg);
                const int32_t sign = neg ? -1 : 1;
                R.s32(v0, uint32_t(sign));
                R.fbits(0, uint32_t(sign));
                c->f[1] = FPU_CVT_S_W(sign);
                R.s32(v0, bitsOf(limit) & 0xFFFF0000u);
                R.u64(v0, bitsOf(limit));
                R.fbits(0, bitsOf(limit));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                g.write<float>(p + field, c->f[0]);
                return true;
            };

            const uint8_t control = g.read<uint8_t>(p + kControl);
            R.ze32(a0, control);
            if (control != T.cpuControl)
            {
                hit(T_NotCpu);
                return finish();
            }
            // ---- the aim: the point plus his jitter, inside the pitch
            {
                const int16_t jx = g.read<int16_t>(p + kJitterX), jz = g.read<int16_t>(p + kJitterZ);
                R.fbits(0, uint32_t(int32_t(jx)));
                c->f[0] = FPU_CVT_S_W(int32_t(jx));
                c->f[0] = FPU_ADD_S(c->f[12], c->f[0]);
                g.write<float>(p + kAimX, c->f[0]);
                R.s32(v0, uint32_t(int32_t(jz)));
                R.fbits(0, uint32_t(int32_t(jz)));
                c->f[0] = FPU_CVT_S_W(int32_t(jz));
                c->f[1] = FPU_ADD_S(c->f[13], c->f[0]);
                g.write<float>(p + kAimZ, c->f[1]);
                if (clampAim(kAimZ, T.maxZ))
                    hit(T_ClampZ);
            }
            PES6_CALL(fnInPlay, 0x984388u);
            if (R(v0) == 0u)
            {
                hit(T_DeadBall);
                if (clampAim(kAimX, T.maxXDead))
                    hit(T_ClampDead);
            }
            else
            {
                R.u64(a0, R(s1));
                PES6_CALL(fnBallInAttackZone, 0x9844B0u);
                const bool zone = R(v0) != 0u;
                hit(zone ? T_Zone : T_Open);
                const bool clamped = clampAim(kAimX, zone ? T.maxXZone : T.maxXOpen);
                if (clamped)
                    hit(zone ? T_ClampZone : T_ClampOpen);
                PES6_BACK(zone ? (clamped ? 0x984524u : 0x9844DCu) : (clamped ? 0x984590u : 0x984548u), 0x984400u);
            }
            // ---- 0x984400: the measure to the aim; a new jitter when standing near it
            {
                R.f(1, g.read<float>(p + kAimX));
                R.f(0, g.read<float>(p + kAimZ));
                const int32_t ax = FPU_CVT_W_S(c->f[1]), az = FPU_CVT_W_S(c->f[0]);
                R.fbits(1, uint32_t(ax));
                R.fbits(0, uint32_t(az));
                R.s32(a1, uint32_t(ax));
                R.s32(a2, uint32_t(az));
                R.u64(a0, R(s1));
                PES6_CALL(fnAimMeasure, 0x984418u);
                R.ze32(v1, g.read<uint8_t>(p + kControl));
                R.u64(s0, R(v0));
                R.s32(v0, 7u);
                bool still = R(v1) == 7u;
                if (still)
                {
                    R.ze32(v1, g.read<uint16_t>(p + kActionClass));
                    R.s32(v0, 4u);
                    still = R(v1) == 4u;
                }
                if (still)
                {
                    R.s32(at, 0x00010000u);
                    R.u64(at, int64_t(R(s0)) < int64_t(T.stillDistance) ? 1u : 0u);
                    still = R(at) != 0u;
                }
                if (still)
                {
                    R.s32(v0, uint32_t(g.read<int32_t>(p + kSpeed)));
                    still = R(v0) == 0u;
                }
                if (still)
                {
                    R.u64(a0, R(s1));
                    PES6_CALL(fnOwnStride, 0x984460u);
                    still = R(v0) == 0u;
                }
                if (still)
                {
                    hit(T_NewJitter);
                    R.s32(a0, uint32_t(T.jitterSteps));
                    PES6_CALL(fnRandom, 0x984470u);
                    R.s32(v0, R.u32(v0) * uint32_t(T.jitterStep) - uint32_t(T.jitterBase));
                    R.s32(a0, uint32_t(T.jitterSteps));
                    g.write<uint16_t>(p + kJitterX, uint16_t(R.u32(v0)));
                    PES6_CALL(fnRandom, 0x984484u);
                    R.s32(v0, R.u32(v0) * uint32_t(T.jitterStep) - uint32_t(T.jitterBase));
                    g.write<uint16_t>(p + kJitterZ, uint16_t(R.u32(v0)));
                }
            }
            // ---- 0x984498: the run itself
            R.u64(a0, R(s1));
            PES6_CALL(fnRunVeto, 0x984498u);
            if (R(v0) != 0u)
            {
                hit(T_Veto);
                return finish();
            }
            R.u64(a0, R(s1));
            R.u64(a1, R(s0));
            PES6_CALL(fnRunPrepare, 0x98459Cu);
            PES6_CALL(fnInPlay, 0x9845A4u);
            if (R(v0) != 0u)
            {
                R.u64(a1, R(s0));
                R.u64(a0, R(s1));
                PES6_CALL(fnRunSprint, 0x9845B8u);
                if (R(v0) != 0u)
                {
                    hit(T_Sprint);
                    R.s32(v0, uint32_t(g.read<int32_t>(p + kButtons)));
                    R.u64(v0, R(v0) | T.sprintBit);
                    g.write<uint32_t>(p + kButtons, R.u32(v0));
                }
            }
            hit(T_Order);
            R.f(12, g.read<float>(p + kAimX));
            R.u64(a0, R(s1));
            R.f(13, g.read<float>(p + kAimZ));
            R.s32(a1, 22u);
            PES6_CALL(fnMoveOrder, 0x9845E0u);
            return finish();
        }

        // =============================================================================================================
        // 0x922120 Pes6AiRole_ManualStrategies (a0 = the player; training_free): after the role adjuster, in play and
        //   with the keeper not holding the ball (0x591F14 = 0), each of his team's 4 manual strategy slots
        //   (0xCB52BF + 4 x team, 0x984E90; a repeated strategy counts once) moves the point:
        //   1 (with the ball): z toward the centre by 2 % with the play in his half (0x98F7E0), else 5 % / 10 % / 18 %
        //     for |ball x| below 4488 / 6732.5 / beyond, for roles 0, 5 and from 10 (not the other defenders);
        //   2 / 3 (with the ball, not the forwards 29-40): z 2/10 toward the touch line +-8729 (2: +z for side 0, 3:
        //     -z; the other way for side 1): an attack down one flank;
        //   4 (with the ball, not the forwards): a point on the far side of the ball beyond +-4364.5 goes 2/10 further
        //     toward that touch line (keep the far flank wide);
        //   5: roles from 22 mirror z (swap flanks);
        //   7 (without the ball, pressing): k = 20 / 15 / 10 by the tactics byte 0x5A2184 + 360 x team (halved in
        //     phase 4); roles below 10: x (k - 10) % toward the ball then dir x 768 back, z k %; the others x k %, z
        //     (k - 5) %; on his positioning turn when running (speed +0x1C >= 6400 - 12 x fatigue +0x5C) his energy
        //     drops (0xA99360(p, 100 x (-k / 3)));
        //   8 (counter-attack): k by the byte 0x5A2186 + 360 x team; roles 24-28 (unless that byte is 2) x (k + 10) %
        //     and roles 29-40 x (2k + 10) % toward the opponents' line minus dir x 512; the same energy drop;
        //   0 and 6: nothing. Then 0x9229A0 (p) [?].
        constexpr uint32_t kStrategyTable = 0x0092E890u;   // training_free data: u32[9] by strategy -> the label
        constexpr uint32_t kCentreRoleTable = 0x0092E860u; // u32[10] by role (strategy 1)
        constexpr uint32_t kFlankRoleTable = 0x0092E830u;  // u32[12] by role - 29 (strategies 2-4)
        constexpr uint32_t kCounterRoleTable = 0x0092E7E0u; // u32[17] by role - 24 (strategy 8)
        constexpr uint32_t kStNext = 0x922938u, kStCentre = 0x922248u, kStFlank = 0x922338u, kStPress = 0x922540u,
                           kStCounter = 0x922730u, kStMirror = 0x922908u, kStCentreDo = 0x922310u,
                           kStCounterMid = 0x9227C8u, kStCounterFwd = 0x922820u;
        constexpr uint32_t kKeeperHolds = 0x00591F14u;     // u8: the keeper holds the ball
        constexpr uint32_t kWithoutBall = 0x00591E67u;     // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kTickCounter = 0x00591DC4u;     // u32: the tick counter
        constexpr uint32_t kPositioningStride = 0x005926F2u; // u8: one player in n gets his positioning turn
        constexpr uint32_t kTacticsBase = 0x005A2020u;     // + 360 x team: +356 the pressing byte, +358 the counter byte
        constexpr uint32_t kGoalDir = 0x14u;               // s16: the goal direction
        constexpr uint32_t fnPlayInOwnHalf = 0x98F7E0u;    // (p): the play in p's half
        constexpr uint32_t fnEnergy = 0xA99360u;           // (p, delta): the long-term energy change
        constexpr uint32_t fnAfterStrategies = 0x9229A0u;  // (p) [?]
        enum StrategyPath : int
        {
            G_NotInPlay, G_KeeperHolds, G_Duplicate, G_Slot, G_None, G_Centre, G_CentreNoBall, G_CentreOwnHalf,
            G_CentreNear, G_CentreMid, G_CentreFar, G_CentreRole, G_Flank, G_FlankNoBall, G_FlankForward, G_Flank2,
            G_Flank3, G_Switch, G_SwitchNeg, G_SwitchPos, G_Mirror, G_Press, G_PressPhase4, G_PressTurn, G_PressBack,
            G_PressFront, G_Counter, G_CounterMid, G_CounterFwd, G_CounterTurn, G_Count
        };
        const char *const kStrategyNames[G_Count] = {
            "notInPlay", "keeperHolds", "duplicate", "slot", "none", "centre", "centreNoBall", "centreOwnHalf",
            "centreNear", "centreMid", "centreFar", "centreRole", "flank", "flankNoBall", "flankForward", "flank2",
            "flank3", "switch", "switchNeg", "switchPos", "mirror", "press", "pressPhase4", "pressTurn", "pressBack",
            "pressFront", "counter", "counterMid", "counterFwd", "counterTurn"};
        uint64_t g_strategyHits[G_Count];
        const Coverage g_strategyCov{"0x922120 Pes6AiRole_ManualStrategies", kStrategyNames, g_strategyHits, G_Count};
        Result manualStrategies(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::StrategyTuning &T = ai::strategyTuning();
            const uint32_t sp = g.sp() - 112u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 112u) || !Guest::isPlainRam(p, 0x240u))
                return Result::Declined;
            // (a target the recompiled switches do not know: the original runs)
            for (uint32_t i = 0; i < 9u; ++i)
            {
                const uint32_t l = g.read<uint32_t>(kStrategyTable + 4u * i);
                if (l != kStNext && l != kStCentre && l != kStFlank && l != kStPress && l != kStCounter && l != kStMirror)
                    return Result::Declined;
            }
            for (uint32_t i = 0; i < 10u; ++i)
            {
                const uint32_t l = g.read<uint32_t>(kCentreRoleTable + 4u * i);
                if (l != kStCentreDo && l != kStNext)
                    return Result::Declined;
            }
            for (uint32_t i = 0; i < 12u; ++i)
                if (g.read<uint32_t>(kFlankRoleTable + 4u * i) != kStNext)
                    return Result::Declined;
            for (uint32_t i = 0; i < 17u; ++i)
            {
                const uint32_t l = g.read<uint32_t>(kCounterRoleTable + 4u * i);
                if (l != kStCounterMid && l != kStCounterFwd)
                    return Result::Declined;
            }
            auto hit = [](int path) { ++g_strategyHits[path]; };
            // footprint: the prologue (frame of 112: ra, s3-s0 as quadwords, f21, f20)
            R.s32(spr, sp);
            g.write64(sp + 80, g.reg64(ra));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            R.u64(s3, R(a0));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);
            auto finish = [&]() -> Result { // 0x922970
                R.u64(ra, g.read<uint64_t>(sp + 80));
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
                c->f[21] = g.read<float>(sp + 4);
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
                c->f[20] = g.read<float>(sp + 0);
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + 112u);
                c->branch_pc = 0x0092298Cu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const uint8_t team = g.read<uint8_t>(p + kTeam), side = g.read<uint8_t>(p + kSide);
            // f0 = lerp(f12, target, amount) with the target in f13 already
            auto lerpCall = [&](uint32_t fn, uint32_t site) -> bool {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fn, site);
            };
            // z 2/10 toward +-the touch line (the shape of 0x9224D8 and the three like it)
            // (side 0: the target built in a0; side 1: in v0, a0 untouched)
            auto towardTouch = [&](float target, bool inA0, uint32_t site) -> bool {
                R.s32(v0, bitsOf(target) & 0xFFFF0000u);
                R.s32(v1, bitsOf(T.flankTenths));
                if (inA0)
                    R.u64(a0, uint64_t(int64_t(int32_t(bitsOf(target)))));
                R.s32(v0, 0x00CB0000u);
                R.fbits(13, bitsOf(target));
                R.fbits(14, bitsOf(T.flankTenths));
                R.f(12, g.read<float>(kPointZ));
                return lerpCall(fnLerpTenths, site);
            };
            // the positioning turn and the run test, then the energy drop (sites: the call)
            auto energyDrop = [&](int32_t k, uint32_t site, bool &dropped) -> bool {
                dropped = false;
                const uint8_t stride = g.read<uint8_t>(kPositioningStride);
                const uint32_t tick = g.read<uint32_t>(kTickCounter);
                const uint8_t id = g.read<uint8_t>(p + 0x00u);
                R.s32(v0, 0x00590000u);
                R.ze32(a0, stride);
                R.s32(v0, tick);
                if (stride != 0u)
                {
                    c->lo = uint64_t(int64_t(int32_t(tick / stride)));
                    c->hi = uint64_t(int64_t(int32_t(tick % stride)));
                }
                else
                {
                    c->lo = 0xFFFFFFFFFFFFFFFFull;
                    c->hi = uint64_t(int64_t(int32_t(tick)));
                }
                R.u64(v1, c->hi);
                R.ze32(v0, id);
                if (stride != 0u)
                {
                    c->lo = uint64_t(int64_t(int32_t(id) / int32_t(stride)));
                    c->hi = uint64_t(int64_t(int32_t(id) % int32_t(stride)));
                }
                else
                {
                    c->lo = 0xFFFFFFFFFFFFFFFFull;
                    c->hi = uint64_t(int64_t(int32_t(id)));
                }
                R.u64(v0, c->hi);
                if (R(v1) != R(v0))
                    return true;
                const uint8_t fatigue = g.read<uint8_t>(p + kFatigue);
                const int32_t speed = g.read<int32_t>(p + kSpeed);
                const int32_t runSpeed = T.runSpeed - T.runSpeedFatigue * int32_t(fatigue);
                R.ze32(a0, fatigue);
                R.s32(a1, uint32_t(speed));
                R.s32(v1, uint32_t(fatigue) * 12u);
                R.s32(v0, uint32_t(runSpeed));
                R.u64(v0, int64_t(int32_t(speed)) < int64_t(runSpeed) ? 1u : 0u);
                if (R(v0) != 0u)
                    return true;
                dropped = true;
                const int32_t negK = -k;
                R.s32(v1, uint32_t(negK));
                R.u64(v0, 0x55555556u);
                const int64_t m = int64_t(0x55555556) * negK;
                c->lo = uint64_t(int64_t(int32_t(m)));
                c->hi = uint64_t(int64_t(int32_t(m >> 32)));
                R.s32(v1, uint32_t(negK) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s3));
                const int32_t third = negK / 3;
                R.s32(v1, uint32_t(third) * 5u);
                R.s32(v0, uint32_t(third) * 25u);
                R.s32(a1, uint32_t(third * T.energyPerThird));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(fnEnergy, site);
            };

            PES6_CALL(fnInPlay, 0x922140u);
            if (R(v0) == 0u)
            {
                hit(G_NotInPlay);
                return finish();
            }
            R.s32(v1, 0x00590000u);
            R.ze32(v1, g.read<uint8_t>(kKeeperHolds));
            if (R(v1) != 0u)
            {
                hit(G_KeeperHolds);
                return finish();
            }
            // ---- his team's 4 strategy slots, copied to the frame (sp + 108)
            {
                const int16_t gd = g.read<int16_t>(p + kGoalDir);
                const uint32_t slots = kStrategies + 4u * team;
                uint8_t s[4];
                for (int i = 0; i < 4; ++i)
                    s[i] = g.read<uint8_t>(slots + uint32_t(i));
                R.s32(a0, uint32_t(int32_t(gd)));
                R.ze32(v1, team);
                R.s32(s2, sp + 108u);
                R.u64(a3, 0);
                R.u64(a2, R(s2));
                R.fbits(0, uint32_t(int32_t(gd)));
                R.s32(v1, uint32_t(team) << 2);
                R.s32(a1, s[0]);
                c->f[2] = FPU_CVT_S_W(int32_t(gd));
                R.ze32(a1, s[0]);
                R.ze32(a0, s[1]);
                R.ze32(v1, s[2]);
                g.write<uint8_t>(sp + 108u, s[0]);
                g.write<uint8_t>(sp + 109u, s[1]);
                R.ze32(v0, s[3]);
                g.write<uint8_t>(sp + 110u, s[2]);
                g.write<uint8_t>(sp + 111u, s[3]);
                R.s32(v0, slots + 3u);
                R.ze32(v0, s[3]);
            }
            // a strategy repeated in a later slot is cleared there (the original's double loop, with its checkpoints)
            for (;;) // 0x9221AC: a3 = the slot compared with all others (a2 = its byte)
            {
                R.u64(a1, 0);
                R.u64(a0, R(s2));
                for (;;) // 0x9221B8
                {
                    if (R(a3) != R(a1))
                    {
                        const uint8_t mine = g.read<uint8_t>(R.u32(a2)), other = g.read<uint8_t>(R.u32(a0));
                        R.ze32(v1, mine);
                        R.ze32(v0, other);
                        if (mine == other)
                        {
                            hit(G_Duplicate);
                            g.write<uint8_t>(R.u32(a0), 0);
                        }
                    }
                    R.s32(a1, R.u32(a1) + 1u);
                    const bool more = int64_t(R(a1)) < 4;
                    R.u64(v0, more ? 1u : 0u);
                    R.s32(a0, R.u32(a0) + 1u);
                    if (!more)
                        break;
                    PES6_BACK(0x9221E0u, 0x9221B8u);
                }
                R.s32(a3, R.u32(a3) + 1u);
                const bool more = int64_t(R(a3)) < 4;
                R.u64(v0, more ? 1u : 0u);
                R.s32(a2, R.u32(a2) + 1u);
                if (!more)
                    break;
                PES6_BACK(0x9221F0u, 0x9221ACu);
            }
            R.s32(v0, bitsOf(T.pressBack) & 0xFFFF0000u);
            R.u64(s1, 0);
            R.fbits(1, bitsOf(T.pressBack));
            R.s32(v0, bitsOf(T.counterShort) & 0xFFFF0000u);
            R.fbits(0, bitsOf(T.counterShort));
            c->f[21] = FPU_MUL_S(c->f[1], c->f[2]); // dir x 768
            c->f[20] = FPU_MUL_S(c->f[0], c->f[2]); // dir x 512

            // ---- the strategies, slot by slot (0x922218)
            for (;;)
            {
                const uint8_t strategy = g.read<uint8_t>(R.u32(s2));
                R.ze32(a1, strategy);
                R.u64(at, strategy < 9u ? 1u : 0u);
                uint32_t label = kStNext;
                if (strategy < 9u)
                {
                    label = g.read<uint32_t>(kStrategyTable + 4u * strategy);
                    R.s32(v1, kStrategyTable);
                    R.s32(v0, kStrategyTable + 4u * strategy);
                    R.s32(v0, label);
                }
                hit(G_Slot);
                const uint8_t role = g.read<uint8_t>(p + kRole);
                auto withoutBall = [&]() -> bool { // 0x591E67[team] == 1 (a0 = team, v0 = 1, v1 = the flag)
                    R.ze32(a0, team);
                    R.s32(v1, 0x00591E00u);
                    R.s32(v0, 1u);
                    R.s32(v1, 0x00591E00u + team);
                    R.ze32(v1, g.read<uint8_t>(kWithoutBall + team));
                    return R(v1) == 1u;
                };
                if (label == kStCentre)
                {
                    hit(G_Centre);
                    if (withoutBall())
                        hit(G_CentreNoBall);
                    else
                    {
                        R.u64(a0, R(s3));
                        PES6_CALL(fnPlayInOwnHalf, 0x922268u);
                        int32_t percent;
                        if (R(v0) != 0u)
                        {
                            hit(G_CentreOwnHalf);
                            percent = T.centrePercent[0];
                        }
                        else
                        {
                            const uint32_t ball = g.read<uint32_t>(kBallPtr);
                            R.s32(v0, ball);
                            R.f(1, g.read<float>(ball + kBallX));
                            c->f[2] = FPU_ABS_S(c->f[1]);
                            R.s32(v0, bitsOf(T.centreNear) & 0xFFFF0000u);
                            R.u64(v0, bitsOf(T.centreNear));
                            R.fbits(0, bitsOf(T.centreNear));
                            bool lt = FPU_C_OLT_S(c->f[2], c->f[0]);
                            R.fcc(lt);
                            if (lt)
                            {
                                hit(G_CentreNear);
                                percent = T.centrePercent[1];
                            }
                            else
                            {
                                c->f[1] = FPU_ABS_S(c->f[1]);
                                R.s32(v0, bitsOf(T.centreMid) & 0xFFFF0000u);
                                R.u64(v0, bitsOf(T.centreMid));
                                R.fbits(0, bitsOf(T.centreMid));
                                lt = FPU_C_OLT_S(c->f[1], c->f[0]);
                                R.fcc(lt);
                                hit(lt ? G_CentreMid : G_CentreFar);
                                percent = T.centrePercent[lt ? 2 : 3];
                            }
                        }
                        R.s32(a0, uint32_t(percent));
                        R.ze32(v0, role);
                        R.u64(at, role < 10u ? 1u : 0u);
                        uint32_t roleLabel = kStCentreDo;
                        if (role < 10u)
                        {
                            roleLabel = g.read<uint32_t>(kCentreRoleTable + 4u * role);
                            R.s32(v1, kCentreRoleTable);
                            R.s32(v0, kCentreRoleTable + 4u * role);
                            R.s32(v0, roleLabel);
                        }
                        if (roleLabel == kStCentreDo)
                        {
                            hit(G_CentreRole);
                            R.s32(v0, 0x00CB0000u);
                            R.fbits(0, uint32_t(percent));
                            R.f(12, g.read<float>(kPointZ));
                            R.fbits(13, 0u);
                            c->f[14] = FPU_CVT_S_W(percent);
                            PES6_CALL(fnLerpPercent, 0x922320u);
                            R.s32(v0, 0x00CB0000u);
                            g.write<float>(kPointZ, c->f[0]);
                        }
                    }
                }
                else if (label == kStFlank)
                {
                    hit(G_Flank);
                    if (withoutBall())
                        hit(G_FlankNoBall);
                    else
                    {
                        R.ze32(v0, role);
                        R.s32(v0, uint32_t(role) - 29u);
                        const bool forward = R(v0) < 12u;
                        R.u64(at, forward ? 1u : 0u);
                        if (forward)
                        {
                            hit(G_FlankForward); // (the table sends roles 29-40 to the next slot)
                            R.s32(v1, kFlankRoleTable);
                            R.s32(v0, kFlankRoleTable + 4u * (uint32_t(role) - 29u));
                            R.s32(v0, g.read<uint32_t>(kFlankRoleTable + 4u * (uint32_t(role) - 29u)));
                        }
                        else
                        {
                            R.s32(v0, 2u);
                            if (strategy != 2u)
                                R.s32(v0, 3u);
                            if (strategy != 2u && strategy != 3u)
                                R.s32(v0, 4u);
                            if (strategy == 2u || strategy == 3u)
                            {
                                hit(strategy == 2u ? G_Flank2 : G_Flank3);
                                const uint8_t s = g.read<uint8_t>(p + kSide);
                                R.ze32(v0, s);
                                const bool plus = (s == 0u) == (strategy == 2u);
                                const float target = plus ? T.touchLine : FPU_NEG_S(T.touchLine);
                                const uint32_t site = strategy == 2u ? (s == 0u ? 0x9224FCu : 0x922528u)
                                                                     : (s == 0u ? 0x922494u : 0x9224C0u);
                                if (!towardTouch(target, s == 0u, site))
                                    return Result::Resumed;
                                R.s32(v0, 0x00CB0000u);
                                g.write<float>(kPointZ, c->f[0]);
                            }
                            else if (strategy == 4u)
                            {
                                hit(G_Switch);
                                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                                R.s32(v0, ball);
                                R.fbits(0, 0u);
                                R.f(1, g.read<float>(ball + kBallZ));
                                const bool ballNeg = FPU_C_OLT_S(c->f[1], c->f[0]);
                                R.fcc(ballNeg);
                                R.s32(v0, 0x00CB0000u);
                                R.f(12, g.read<float>(kPointZ));
                                const float wide = ballNeg ? T.farWide : FPU_NEG_S(T.farWide);
                                R.s32(ballNeg ? v1 : v0, bitsOf(wide) & 0xFFFF0000u);
                                R.u64(v0, uint64_t(int64_t(int32_t(bitsOf(wide)))));
                                R.fbits(0, bitsOf(wide));
                                const bool stay = ballNeg ? FPU_C_OLE_S(c->f[12], c->f[0]) : !FPU_C_OLT_S(c->f[12], c->f[0]);
                                R.fcc(ballNeg ? stay : !stay);
                                if (!stay)
                                {
                                    hit(ballNeg ? G_SwitchPos : G_SwitchNeg);
                                    const float target = ballNeg ? T.touchLine : FPU_NEG_S(T.touchLine);
                                    R.s32(v1, bitsOf(target) & 0xFFFF0000u);
                                    R.s32(v0, bitsOf(T.flankTenths));
                                    R.u64(v1, uint64_t(int64_t(int32_t(bitsOf(target)))));
                                    R.fbits(13, bitsOf(target));
                                    R.fbits(14, bitsOf(T.flankTenths));
                                    PES6_CALL(fnLerpTenths, ballNeg ? 0x922408u : 0x922458u);
                                    R.s32(v0, 0x00CB0000u);
                                    g.write<float>(kPointZ, c->f[0]);
                                }
                            }
                        }
                    }
                }
                else if (label == kStMirror)
                {
                    R.ze32(v0, role);
                    R.u64(v0, int64_t(role) < int64_t(T.mirrorRole) ? 1u : 0u);
                    if (R(v0) == 0u)
                    {
                        hit(G_Mirror);
                        R.s32(v1, 0x00CB0000u);
                        R.s32(v0, 0xBF800000u);
                        R.f(0, g.read<float>(kPointZ));
                        R.fbits(1, 0xBF800000u); // -1
                        R.s32(v0, 0x00CB0000u);
                        c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                        g.write<float>(kPointZ, c->f[0]);
                    }
                }
                else if (label == kStPress)
                {
                    hit(G_Press);
                    R.ze32(a0, team);
                    R.s32(v0, 0x00590000u);
                    R.s32(a2, 1u);
                    R.s32(v0, 0x00591E00u + team);
                    R.ze32(v0, g.read<uint8_t>(kWithoutBall + team));
                    if (R(v0) == R(a2))
                    {
                        const uint8_t tb = g.read<uint8_t>(kTacticsBase + 360u * team + 356u);
                        R.s32(a1, team * 15u);
                        R.s32(a0, team * 360u);
                        R.s32(v1, kTacticsBase + 360u * team);
                        R.ze32(v1, tb);
                        R.s32(v0, 2u);
                        const int32_t k0 = tb == 2u ? T.keenK[2] : tb == 1u ? T.keenK[1] : tb == 0u ? T.keenK[0] : T.keenK[2];
                        R.s32(s0, uint32_t(k0));
                        R.ze32(a0, g.read<uint8_t>(p + 0x00u));
                        PES6_CALL(fnPhaseOf, 0x9225C0u);
                        R.u64(v1, R(v0) & 0xFFu);
                        R.s32(v0, 4u);
                        if (R(v1) == 4u)
                        {
                            hit(G_PressPhase4);
                            const int32_t k = int32_t(R.u32(s0));
                            R.s32(v0, uint32_t(k >> 1));
                            if (k < 0)
                                R.s32(v0, uint32_t((k + 1) >> 1));
                            R.u64(s0, R(v0));
                        }
                        const int32_t k = int32_t(R.u32(s0));
                        bool dropped = false;
                        if (!energyDrop(k, 0x922678u, dropped))
                            return Result::Resumed;
                        if (dropped)
                            hit(G_PressTurn);
                        R.ze32(v0, role);
                        const bool back = int64_t(R(v0)) < 10;
                        R.u64(at, back ? 1u : 0u);
                        if (back)
                            PES6_BACK(0x922968u, 0x922688u);
                        else
                            PES6_BACK(0x922960u, 0x9226E0u);
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        hit(back ? G_PressBack : G_PressFront);
                        // x toward the ball
                        {
                            const int32_t percent = back ? k - T.pressBackLess : k;
                            R.s32(v1, ball);
                            R.s32(v0, uint32_t(percent));
                            R.fbits(0, uint32_t(percent));
                            R.s32(v0, 0x00CB0000u);
                            R.f(12, g.read<float>(kPointX));
                            R.f(13, g.read<float>(ball + kBallX));
                            c->f[14] = FPU_CVT_S_W(percent);
                            PES6_CALL(fnLerpPercent, back ? 0x9226A0u : 0x9226F4u);
                        }
                        const uint32_t ball2 = g.read<uint32_t>(kBallPtr);
                        if (back)
                        {
                            R.s32(a0, ball2);
                            R.fbits(1, uint32_t(k));
                            c->f[0] = FPU_SUB_S(c->f[0], c->f[21]);
                            R.s32(v1, 0x00CB0000u);
                            R.s32(v0, 0x00CB0000u);
                            g.write<float>(kPointX, c->f[0]);
                            R.f(12, g.read<float>(kPointZ));
                            R.f(13, g.read<float>(ball2 + kBallZ));
                            c->f[14] = FPU_CVT_S_W(k);
                            PES6_CALL(fnLerpPercent, 0x9226CCu);
                        }
                        else
                        {
                            R.s32(v1, ball2);
                            R.s32(v0, 0x00CB0000u);
                            g.write<float>(kPointX, c->f[0]);
                            const int32_t percent = k - T.pressFrontLess;
                            R.s32(a0, uint32_t(percent));
                            R.fbits(0, uint32_t(percent));
                            R.f(12, g.read<float>(kPointZ));
                            R.f(13, g.read<float>(ball2 + kBallZ));
                            c->f[14] = FPU_CVT_S_W(percent);
                            PES6_CALL(fnLerpPercent, 0x92271Cu);
                        }
                        R.s32(v0, 0x00CB0000u);
                        g.write<float>(kPointZ, c->f[0]);
                    }
                }
                else if (label == kStCounter)
                {
                    hit(G_Counter);
                    const uint8_t tb = g.read<uint8_t>(kTacticsBase + 360u * team + 358u);
                    R.s32(a1, team * 15u);
                    R.s32(v1, kTacticsBase + 360u * team);
                    R.s32(v0, 2u);
                    R.ze32(a0, tb);
                    if (tb != 2u)
                        R.s32(v0, 1u);
                    const int32_t k = tb == 2u ? T.keenK[2] : tb == 1u ? T.keenK[1] : tb == 0u ? T.keenK[0] : T.keenK[2];
                    R.s32(s0, uint32_t(k));
                    R.ze32(v0, role);
                    R.s32(v0, uint32_t(role) - 24u);
                    const bool inTable = R(v0) < 17u;
                    R.u64(at, inTable ? 1u : 0u);
                    R.u64(a1, 0);
                    bool moved = false;
                    if (inTable)
                    {
                        const uint32_t roleLabel = g.read<uint32_t>(kCounterRoleTable + 4u * (uint32_t(role) - 24u));
                        R.s32(v1, kCounterRoleTable);
                        R.s32(v0, kCounterRoleTable + 4u * (uint32_t(role) - 24u));
                        R.s32(v0, roleLabel);
                        const bool fwd = roleLabel == kStCounterFwd;
                        if (!fwd)
                            R.s32(v0, 2u);
                        if (fwd || tb != 2u)
                        {
                            hit(fwd ? G_CounterFwd : G_CounterMid);
                            const int32_t percent = fwd ? 2 * k + T.counterPercentBase : k + T.counterPercentBase;
                            const uint8_t s = g.read<uint8_t>(p + kSide);
                            R.s32(v0, uint32_t(percent));
                            R.ze32(a0, s);
                            R.fbits(0, uint32_t(percent));
                            R.s32(v1, 0x00591E00u);
                            c->f[14] = FPU_CVT_S_W(percent);
                            R.s32(v0, 0x00CB0000u);
                            R.u64(a0, uint64_t(s ^ 1u));
                            R.s32(a0, (s ^ 1u) << 2);
                            R.s32(v1, 0x00591E00u + ((s ^ 1u) << 2));
                            R.f(0, g.read<float>(kLineX + 4u * (s ^ 1u)));
                            R.f(12, g.read<float>(kPointX));
                            c->f[13] = FPU_SUB_S(c->f[0], c->f[20]);
                            PES6_CALL(fnLerpPercent, fwd ? 0x922854u : 0x922804u);
                            R.s32(v0, 0x00CB0000u);
                            R.s32(a1, 1u);
                            g.write<float>(kPointX, c->f[0]);
                            moved = true;
                        }
                    }
                    if (moved)
                    {
                        bool dropped = false;
                        if (!energyDrop(k, 0x9228F8u, dropped))
                            return Result::Resumed;
                        if (dropped)
                            hit(G_CounterTurn);
                    }
                }
                else
                    hit(G_None);
                // 0x922938: the next slot
                R.s32(s1, R.u32(s1) + 1u);
                const bool more = int64_t(R(s1)) < 4;
                R.u64(v0, more ? 1u : 0u);
                R.s32(s2, R.u32(s2) + 1u);
                if (!more)
                    break;
                PES6_BACK(0x922940u, 0x922218u);
            }
            R.u64(a0, R(s3));
            PES6_CALL(fnAfterStrategies, 0x922948u);
            return finish();
        }
#undef PES6_CALL
#undef PES6_BACK
#undef PES6_CALL_B
    }

    void addAiRolesRewrites()
    {
        struct Def
        {
            const char *name;
            uint32_t addr;
            RewriteFn fn;
            uint32_t returns;
            const char *image = "game";
        };
        const Def defs[] = {
            {"Pes6AiRole_WideAttack", 0x00978910u, &wideAttack, 0},
            {"Pes6AiRole_Striker", 0x00976510u, &striker, 0},
            {"Pes6AiRole_CentralMidfield", 0x009783E0u, &centralMidfield, 0},
            {"Pes6AiRole_FullBackOverlap", 0x00975DE0u, &fullBackOverlap, 0},
            {"Pes6AiRole_BackLine", 0x00975950u, &backLine, 0},
            {"Pes6AiRole_DefendLine", 0x00974B50u, &defendLine, 0},
            {"Pes6AiRole_MidfieldScreen", 0x00977330u, &midfieldScreen, 0},
            {"Pes6AiRole_ForwardOutlet", 0x00976280u, &forwardOutlet, 0},
            {"Pes6AiRole_FullBackCover", 0x00974510u, &fullBackCover, 0},
            {"Pes6AiRole_RunToPoint", 0x009842D0u, &runToPoint, 0},
            {"Pes6AiRole_ManualStrategies", 0x00922120u, &manualStrategies, 0, "training_free"},
        };
        for (const Def &d : defs)
        {
            Rewrite r{d.name, "aipos", d.addr, d.fn, false, 4000000, 200000, 1024, d.returns, {}};
            r.image = d.image;
            r.wholeRam = true;
            add(r);
        }
    }
}
