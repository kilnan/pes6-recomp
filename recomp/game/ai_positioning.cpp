// The original AI's off-ball positioning, rewritten readable (docs/GAME_AI.md §7, docs/REWRITE.md §28), group aipos:
//   0x9E20D0  Pes6Ai_FormationPoint (game.ovl): the team's focus point and the player's formation point (§7.2);
//   0x912D50  Pes6Ai_OffBallPoint (training_free.ovl): the team with the ball (below, §7.3);
//   0x912530  Pes6Ai_DefensivePoint (training_free.ovl): the team without the ball (§7.4).
// training_free.ovl is the slot-5 overlay that stays loaded during a match, despite its name (GAME_INTERNALS.md §8.3).
//
//   0x912D50  Pes6Ai_OffBallPoint(player, run): where a CPU player stands when his team is not on the ball in a
//             "normal" phase. Called by 0x96F290 on the player's positioning turn (one player in n per tick, run = 0)
//             and by many behaviours (run = 1: then 0x9842D0 also runs him there). Output: 0xCB531C/0xCB5320 (x, z)
//             and MatchPlayer::beyondLine. In order:
//               1. the formation point (0x9E20D0: the formation slot slid along the pitch and across it by the team's
//                  focus point, GAME_AI.md §7.2), pushed forward by 2304;
//               2. pulled towards the side's reference x 0x591E80[side] by the team's 0x591EEE level (x 8 %);
//               3. the role adjuster (formation role 8..40 -> one of 7 functions) and 0x922120;
//               4. the opponents' last line: 0x591E90[other side] or the most advanced (towards their own goal) of
//                  their 10 outfield players on the pitch and moving, each at (aim x + 2 x position x) / 3;
//               5. the depth to keep behind it: by team phase and a squad ability; near the focus point by another
//                  ability; 256 in the opponents' box;
//               6. clamp at 11769 forward; stay `margin` behind the line; a player past the line steps back to it
//                  (16 behind, or 272 behind himself), the line projected by the last defender's x speed, z halved;
//               7. run = 1: 0x9842D0(player, x, z).
//
// How it is written: the logic reads as the game does it (named fields, the PS2 float operations of ps2_math.h in
// the original's order, the constants in OffBallTuning). Every call goes through the function table, every backward
// branch of the original is a real checkpoint, and at each call and at the end the registers are left as the
// original leaves them: those lines are marked "footprint" (docs/REWRITE.md §1, §4.4) and carry no game logic.
#include "ai_positioning.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace pes6::ai
{
    namespace
    {
        OffBallTuning g_tuning;
        FormationTuning g_formation;
        DefensiveTuning g_defensive;
        OffBallHook g_hook = nullptr;
        void *g_hookUser = nullptr;
        int g_logLeft = 0; // PES6_AI_TUNE=log=N: print the first N points
    }
    OffBallTuning &offBallTuning() { return g_tuning; }
    FormationTuning &formationTuning() { return g_formation; }
    DefensiveTuning &defensiveTuning() { return g_defensive; }
    void setOffBallHook(OffBallHook hook, void *user)
    {
        g_hook = hook;
        g_hookUser = user;
    }
}

namespace pes6::rewrite
{
    namespace
    {
        using game::MatchPlayer;
        using namespace ps2;

        // ---- the data the positioning reads and writes
        // game.ovl's bss: the positioning's work area
        constexpr uint32_t kPointX = 0x00CB531Cu;   // float: the point being computed (x along the pitch)
        constexpr uint32_t kPointZ = 0x00CB5320u;   // float: ... (z across)
        constexpr uint32_t kPointDir = 0x00CB5324u; // float: the player's goal direction (+1/-1) as a float
        constexpr uint32_t kFocusX = 0x00CB5328u;   // float[2] by side: the team's focus point x (0x9E20D0: the ball,
                                                    //   its predicted spot or the restart's spot)
        // the match state (0x591A30..)
        constexpr uint32_t kSidePullX = 0x00591E80u;  // float[2] by side: the x the point is pulled towards [?]
        constexpr uint32_t kSideLineX = 0x00591E90u;  // float[2] by side: where a side's line starts [?]
        constexpr uint32_t kTeamPullLevel = 0x00591EEEu; // u8[2] by team: 0..4, x 8 = the pull in percent [I]
        constexpr uint32_t kPositioningStride = 0x005926F2u; // u8: one player in n gets his positioning turn
        // the squads (Pes6MatchSquads): [2][32] x 0x348; the bytes the positioning reads
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kSquadLineAbility = 0x6Au;  // & 0x7F: the depth kept behind the line [?: which ability]
        constexpr uint32_t kSquadNearFlags = 0x7Bu;    // bit 7: keep 1024 back near the focus [?]
        constexpr uint32_t kSquadNearAbility = 0x81u;  // & 0x7F: the depth near the focus [?]
        // the role adjusters: a jump table in training_free's data, roles 8..40
        constexpr uint32_t kRoleTable = 0x0092E420u;
        struct RoleAdjuster
        {
            uint32_t label, fn; // the table's target (the JAL) and the function it calls
        };
        constexpr RoleAdjuster kRoleAdjusters[] = {
            {0x912E4Cu, 0x976510u}, {0x912E5Cu, 0x978F00u}, {0x912E6Cu, 0x978910u}, {0x912E7Cu, 0x9783E0u},
            {0x912E8Cu, 0x977EA0u}, {0x912E9Cu, 0x975DE0u}, {0x912EACu, 0x975950u},
        };
        constexpr uint32_t kRoleDefault = 0x912EACu; // roles outside 8..40
        uint32_t roleAdjuster(uint32_t label)
        {
            for (const RoleAdjuster &r : kRoleAdjusters)
                if (r.label == label)
                    return r.fn;
            return 0;
        }

        // the functions it calls (all through the function table)
        constexpr uint32_t fnFormationPoint = 0x9E20D0u;  // the formation point and the team's focus point
        constexpr uint32_t fnNearSideLine = 0x904820u;    // |0x591E80[side] - x| < 256 * a1 (a1 = 0 here: false)
        constexpr uint32_t fnLerpPercent = 0x9835C0u;     // f0 = lerp(f12, f13, f14 %), f14 <= 0 / >= 100 clamp
        constexpr uint32_t fnLateral = 0x922120u;         // after the role adjuster [?]
        constexpr uint32_t fnOpponentKeeper = 0xAFBA70u;  // the other team's first record (12 or 1)
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;         // the player takes part (active, not sent off ...)
        constexpr uint32_t fnTeamPhase = 0x98ED30u;       // MatchPlayer::teamPhase of an id
        constexpr uint32_t fnRescale = 0x288670u;         // (v - base) * 100 / (100 - base), 0 at or below base
        constexpr uint32_t fnInOpponentBox = 0x98F290u;   // dir * x > 9241 and |z| < 5160
        constexpr uint32_t fnLastDefender = 0x914930u;    // the id of a side's deepest outfield player
        constexpr uint32_t fnRunTo = 0x9842D0u;           // aim the player at (f12, f13)

        // ---- the machine: registers as the generated code writes them (SET_GPR_*: the low 64 bits, the high half kept)
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, s0 = 16, s1 = 17, s2 = 18, s3 = 19, spr = 29, ra = 31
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
            void acc(float v) { c->f_acc = v; }
        };
        uint32_t bitsOf(float v)
        {
            uint32_t b;
            std::memcpy(&b, &v, 4);
            return b;
        }
        float sabs(float v) { return std::fabs(v); } // abs.s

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

        void parseTuning()
        {
            const char *env = std::getenv("PES6_AI_TUNE");
            if (!env)
                return;
            ai::OffBallTuning &t = ai::offBallTuning();
            char buf[512];
            std::snprintf(buf, sizeof buf, "%s", env);
            for (char *tok = std::strtok(buf, ","); tok; tok = std::strtok(nullptr, ","))
            {
                char *eq = std::strchr(tok, '=');
                if (!eq)
                    continue;
                *eq = 0;
                const float v = std::strtof(eq + 1, nullptr);
                if (!std::strcmp(tok, "log"))
                    ai::g_logLeft = int(v);
                else if (!std::strcmp(tok, "push"))
                    t.pushForward = v;
                else if (!std::strcmp(tok, "pull"))
                    t.pullPerLevel = int32_t(v);
                else if (!std::strcmp(tok, "margin")) // all phases' base depth behind the line, + this
                    for (float &m : t.lineMarginBase)
                        m += v;
                else if (!std::strcmp(tok, "maxdepth"))
                    t.maxDepth = v;
                else if (!std::strcmp(tok, "near"))
                    t.nearFocus = v;
                else if (!std::strcmp(tok, "slide")) // the formation's forward slide, in grid cells
                    ai::formationTuning().depthSlideCells = int32_t(v);
                else if (!std::strcmp(tok, "width")) // the formation's lateral range
                    ai::formationTuning().lateralShift = int32_t(v);
                else
                    std::fprintf(stderr, "[aipos] PES6_AI_TUNE: unknown key %s\n", tok);
            }
            std::fprintf(stderr, "[aipos] tuning: push %.0f pull %d margin %.0f/%.0f/%.0f/%.0f maxdepth %.0f near %.0f log %d\n",
                         t.pushForward, t.pullPerLevel, t.lineMarginBase[0], t.lineMarginBase[1], t.lineMarginBase[2],
                         t.lineMarginBase[4], t.maxDepth, t.nearFocus, ai::g_logLeft);
        }

        // =============================================================================================================
        // 0x912D50 Pes6Ai_OffBallPoint (a0 = the player, a1 = run: 1 = also run him there)
        Result offBallPoint(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::OffBallTuning &T = ai::offBallTuning();
            const uint32_t sp = g.sp() - 96u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 96u) || !Guest::isPlainRam(p, sizeof(MatchPlayer)))
                return Result::Declined;
            for (uint32_t i = 0; i < 33u; ++i) // (a role target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kRoleTable + 4u * i);
                if (label == kRoleDefault || !roleAdjuster(label)) // (the switch has the 6 labels, not the default)
                    return Result::Declined;
            }
            // the player's fields, read live (the callees run between the reads)
#define PL(field) g.read<decltype(MatchPlayer::field)>(p + offsetof(MatchPlayer, field))
            const uint8_t side = PL(side), team = PL(team), slot = PL(slot);
            const uint32_t squadPlayer = kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
            ai::OffBallPoint out{};
            out.player = PL(id);

            // footprint: the prologue (frame of 96: ra, s0-s3 as quadwords, f20/f21)
            R.s32(spr, sp);
            g.write64(sp + 80, g.reg64(ra));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            R.u64(s3, R(a0));
            g.write128(sp + 32, g.reg128(17));
            R.u64(s2, R(a1));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);
            const bool run = (R(s2) & 0xFFu) == 1u;

            // ---- 1. the formation point, pushed forward
            PES6_CALL(fnFormationPoint, 0x912D74u);
            const int32_t goalDir = PL(goalDirection);
            const float dir = fromInt(goalDir);
            const float formation = g.read<float>(kPointX);
            const float sum0 = add(0.0f, formation); // adda.s
            g.write<float>(kPointDir, dir);
            g.write<float>(kPointX, add(sum0, mul(T.pushForward, dir)));
            // ---- 2. the pull towards the side's reference x: level x 8 percent
            const int32_t level = g.read<uint8_t>(kTeamPullLevel + team);
            float pullPercent = fromInt(level * T.pullPerLevel);
            // footprint
            R.s32(a3, uint32_t(goalDir));
            R.s32(a2, 0x00CB0000u);
            R.u64(a0, R(s3));
            R.u64(a1, 0);
            R.s32(v1, kTeamPullLevel);
            R.s32(v0, uint32_t(level) << 3);
            R.fbits(0, uint32_t(level) << 3);
            R.f(1, formation);
            R.fbits(2, 0x45100000u); // 2304
            R.f(3, dir);
            R.acc(sum0);
            R.f(20, pullPercent);
            PES6_CALL(fnNearSideLine, 0x912DD8u); // (p, 0): always false
            if (R(v0) != 0u)
                pullPercent = 0.0f;
            const float pullX = g.read<float>(kSidePullX + 4u * side);
            float x = g.read<float>(kPointX);
            // footprint
            R.s32(v1, kSidePullX);
            R.ze32(a0, side);
            R.s32(v0, kSidePullX + 4u * side);
            R.f(12, x);
            R.f(13, pullX);
            R.f(14, pullPercent);
            R.f(20, pullPercent);
            PES6_CALL(fnLerpPercent, 0x912E0Cu);
            x = c->f[0];
            g.write<float>(kPointX, x);

            // ---- 3. the role adjuster, then 0x922120
            const uint8_t role = PL(formationRole);
            R.s32(v0, uint32_t(role) - 8u); // footprint (role - 8; sltiu at)
            const bool roleInTable = R(v0) < 33u;
            R.u64(at, roleInTable ? 1u : 0u);
            uint32_t label = kRoleDefault;
            if (roleInTable)
            {
                R.s32(v1, kRoleTable); // footprint
                label = g.read<uint32_t>(kRoleTable + 4u * (role - 8u));
                R.s32(v0, label);
            }
            R.u64(a0, R(s3));
            PES6_CALL(roleAdjuster(label), label);
            R.u64(a0, R(s3));
            PES6_CALL(fnLateral, 0x912EB8u);

            // ---- 4. the opponents' last line: the start value, then their 10 outfield players
            const uint32_t otherSide = side ^ 1u;
            float line = g.read<float>(kSideLineX + 4u * otherSide);
            // footprint
            R.s32(v1, otherSide << 2);
            R.s32(v0, kSideLineX + 4u * otherSide);
            R.f(21, line);
            R.ze32(a0, PL(id));
            PES6_CALL(fnOpponentKeeper, 0x912EDCu);
            uint32_t first; // the opponents' first outfield record
            R.u64(v1, R(v0) & 0xFFu); // footprint
            R.s32(v1, R.u32(v1) + 1u);
            R.s32(v0, 255u);
            if (R(v1) == R(v0))
            {
                first = 1u;
                R.s32(a0, 1u);
            }
            else
            {
                R.ze32(a0, PL(id));
                PES6_CALL(fnOpponentKeeper, 0x912EF8u);
                first = (R.u32(v0) & 0xFFu) + 1u;
                R.u64(v0, R(v0) & 0xFFu); // footprint
                R.s32(a0, first);
            }
            uint32_t opponent = game::kMatchPlayers + first * game::kMatchPlayerSize;
            // footprint (the loop's registers: s0 = i, s1 = the record)
            R.s32(v1, first * game::kMatchPlayerSize);
            R.s32(v0, game::kMatchPlayers);
            R.u64(s0, 0);
            R.s32(s1, opponent);
            for (uint32_t i = 0;;)
            {
                R.u64(a0, R(s1));
                PES6_CALL(fnOnPitch, 0x912F24u);
                if (R(v0) != 0u)
                {
                    const int32_t moving = g.read<int32_t>(opponent + offsetof(MatchPlayer, speed));
                    R.s32(v0, uint32_t(moving)); // footprint
                    if (moving != 0)
                    {
                        // his x as the line sees it: (aim x + 2 x position x) / 3
                        const float aimX = g.read<float>(opponent + offsetof(MatchPlayer, aimX));
                        const float posX = g.read<float>(opponent + offsetof(MatchPlayer, posX));
                        const float sum = add(add(0.0f, aimX), mul(2.0f, posX));
                        const float seenX = g.fdiv(sum, 3.0f);
                        const float d = g.read<float>(kPointDir);
                        const float lineAhead = mul(line, d), hisAhead = mul(d, seenX);
                        const bool further = lineAhead < hisAhead;
                        // footprint
                        R.f(4, aimX);
                        R.f(6, posX);
                        R.fbits(5, 0x40000000u);
                        R.f(3, sum);
                        R.acc(add(0.0f, aimX));
                        R.f(2, seenX);
                        R.s32(v0, 0x00CB0000u);
                        R.f(0, hisAhead);
                        R.f(1, lineAhead);
                        R.fcc(further);
                        if (further)
                            line = seenX, R.f(21, line);
                    }
                }
                R.s32(s0, ++i);
                R.u64(v0, i < 10u ? 1u : 0u);
                opponent += game::kMatchPlayerSize;
                R.s32(s1, opponent);
                if (i >= 10u)
                    break;
                PES6_BACK(0x912F98u, 0x912F24u);
            }

            // ---- 5. the depth kept behind the line: by team phase and the squad's "line" ability
            R.ze32(a0, PL(id));
            PES6_CALL(fnTeamPhase, 0x912FA0u);
            const uint8_t phase = uint8_t(R(v0));
            out.phase = phase;
            R.u64(v1, R(v0) & 0xFFu); // footprint (v0 = the last constant compared)
            uint32_t site;
            int k; // the tuning's phase slot
            if (phase == 5u || phase == 4u)
                R.s32(v0, phase), site = 0x913178u, k = phase;
            else if (phase == 1u)
                R.s32(v0, 1u), site = 0x913094u, k = 1;
            else if (phase == 0u)
                R.s32(v0, 1u), site = 0x913024u, k = 0;
            else
                R.s32(v0, 1u), site = 0x913104u, k = 2;
            const uint8_t lineAbility = g.read<uint8_t>(squadPlayer + kSquadLineAbility);
            // footprint
            R.s32(a2, team * 105u);
            R.s32(v1, kSquads + team * kSquadTeamStride);
            R.ze32(v0, lineAbility);
            R.u64(a0, lineAbility & 0x7Fu);
            R.s32(a1, 20u);
            PES6_CALL(fnRescale, site);
            const int32_t lineAttr = int32_t(R.u32(v0));
            const int32_t weighted = T.lineMarginWeight[k] * lineAttr;
            float margin = sub(T.lineMarginBase[k], fromInt(weighted));
            // footprint
            static const uint32_t kBaseBits[6] = {0x44800000u, 0x44000000u, 0x43C00000u, 0x43C00000u, 0x43800000u, 0x43800000u};
            R.s32(a0, (phase == 5u || phase == 4u ? 2u : 3u) * uint32_t(lineAttr));
            R.s32(v1, kBaseBits[k]);
            R.fbits(0, kBaseBits[k]);
            R.f(1, fromInt(int32_t(R.u32(a0))));
            R.f(20, margin);

            // ---- near the team's focus point (within 4096 of it): another rule
            float posX = PL(posX);
            float focusX = g.read<float>(kFocusX + 4u * side);
            float off = sabs(sub(focusX, posX));
            const bool nearFocus = off < T.nearFocus;
            out.nearFocus = nearFocus;
            // footprint
            R.s32(a0, uint32_t(side) << 2);
            R.s32(v1, 0x45800000u); // 4096
            R.fbits(0, 0x45800000u);
            R.f(1, off);
            R.fcc(nearFocus);
            if (nearFocus)
            {
                const uint8_t flags = g.read<uint8_t>(squadPlayer + kSquadNearFlags);
                const bool flag = (flags & 0x80u) != 0u;
                // footprint
                R.s32(a1, team * 105u);
                R.s32(a0, kSquads);
                R.s32(v1, squadPlayer);
                R.u64(v0, flag ? 1u : 0u);
                if (flag)
                {
                    margin = T.nearFlagMargin;
                    R.s32(v0, 0xC4800000u); // footprint (-1024)
                    R.f(20, margin);
                }
                else
                {
                    const uint8_t nearAbility = g.read<uint8_t>(squadPlayer + kSquadNearAbility);
                    // footprint
                    R.ze32(v0, nearAbility);
                    R.s32(a1, 40u);
                    R.u64(a0, nearAbility & 0x7Fu);
                    PES6_CALL(fnRescale, 0x913480u);
                    const float nearAttr = fromInt(int32_t(R.u32(v0)));
                    const float scaled = mul(T.nearAttrWeight, nearAttr);
                    margin = -scaled;
                    // footprint
                    R.f(1, nearAttr);
                    R.s32(v0, 0x40A00000u); // 5
                    R.f(0, scaled);
                    R.f(20, margin);
                    PES6_BACK(0x9134A4u, 0x913234u);
                }
                // a further 1024 back when +0x1D9 is set or within 2048 of the focus
                bool extra;
                const uint8_t flag1D9 = PL(unk_1D9);
                R.ze32(v0, flag1D9); // footprint
                if (flag1D9 != 0u)
                    extra = true;
                else
                {
                    posX = PL(posX);
                    focusX = g.read<float>(kFocusX + 4u * side);
                    off = sabs(sub(focusX, posX));
                    extra = off < T.veryNearFocus;
                    // footprint
                    R.s32(v1, uint32_t(side) << 2);
                    R.s32(v0, 0x45000000u); // 2048
                    R.fbits(0, 0x45000000u);
                    R.f(1, off);
                    R.fcc(extra);
                }
                if (extra)
                {
                    margin = sub(margin, T.extraBack);
                    // footprint
                    R.s32(v0, 0x44800000u); // 1024
                    R.fbits(0, 0x44800000u);
                    R.f(20, margin);
                    PES6_BACK(0x9134B4u, 0x91327Cu);
                }
                R.u64(a0, R(s3));
                PES6_CALL(fnInOpponentBox, 0x91327Cu);
                if (R(v0) != 0u)
                {
                    margin = T.inBoxMargin;
                    R.s32(v1, 0x43800000u); // footprint (256)
                    R.f(20, margin);
                }
            }
            out.margin = margin;
            out.line = line;

            // ---- 6. never deeper than maxDepth towards the opponents' goal
            float d = g.read<float>(kPointDir);
            x = g.read<float>(kPointX);
            out.formationX = x;
            const float ahead = mul(d, x);
            const bool withinDepth = ahead <= T.maxDepth;
            // footprint
            R.s32(a0, 0x46370000u);
            R.u64(v1, 0x4637E400u); // 11769
            R.fbits(0, 0x4637E400u);
            R.f(1, ahead);
            R.f(2, d);
            R.fcc(withinDepth);
            if (!withinDepth)
            {
                x = mul(T.maxDepth, d);
                g.write<float>(kPointX, x);
                R.f(0, x); // footprint
                R.s32(v1, 0x00CB0000u);
                PES6_BACK(0x9134C0u, 0x9132C4u);
            }
            // ... and stay `margin` behind the line
            d = g.read<float>(kPointDir);
            x = g.read<float>(kPointX);
            {
                const float lineAhead = sub(mul(d, line), margin), pointAhead = mul(x, d);
                const bool tooFar = lineAhead < pointAhead;
                // footprint
                R.s32(a0, 0x00CB0000u);
                R.s32(v1, 0x00CB0000u);
                R.f(2, d);
                R.f(1, lineAhead);
                R.f(0, pointAhead);
                R.fcc(tooFar);
                if (tooFar)
                {
                    x = sub(add(0.0f, line), mul(margin, d));
                    g.write<float>(kPointX, x);
                    // footprint
                    R.acc(add(0.0f, line));
                    R.f(0, x);
                    PES6_BACK(0x9134D8u, 0x9132ECu);
                }
            }
            // ---- a player already past the line
            d = g.read<float>(kPointDir);
            posX = PL(posX);
            const float lineAhead = mul(d, line), hisAhead = mul(posX, d);
            const bool past = lineAhead < hisAhead;
            // footprint
            R.s32(v1, 0x00CB0000u);
            R.f(2, d);
            R.f(0, lineAhead);
            R.f(1, hisAhead);
            R.fcc(past);
            if (past)
            {
                g.write<uint8_t>(p + offsetof(MatchPlayer, beyondLine), 1u);
                out.beyondLine = true;
                d = g.read<float>(kPointDir);
                x = g.read<float>(kPointX);
                const float sum = add(add(0.0f, T.pastLineSlack), mul(x, d));
                const bool backToLine = mul(d, line) < sum;
                // footprint
                R.s32(v1, 0x00CB0000u);
                R.s32(a0, 0x44800000u); // 1024
                R.f(2, 0.0f);
                R.f(4, d);
                R.f(1, x);
                R.f(3, mul(d, line));
                R.acc(add(0.0f, T.pastLineSlack));
                R.f(0, sum);
                R.fcc(backToLine);
                if (backToLine)
                {
                    x = sub(add(0.0f, line), mul(T.pastLineBack, d)); // 16 behind the line
                    g.write<float>(kPointX, x);
                    x = g.read<float>(kPointX);
                    posX = PL(posX);
                    off = sabs(sub(posX, x));
                    const bool closeToHim = off < T.stepBackNear;
                    // footprint
                    R.acc(add(0.0f, line));
                    R.s32(v0, 0x43800000u); // 256
                    R.fbits(0, 0x43800000u);
                    R.f(1, posX);
                    R.f(3, off);
                    R.fcc(closeToHim);
                    if (closeToHim)
                    {
                        x = sub(add(0.0f, posX), mul(T.stepBack, d)); // a step back from where he is
                        g.write<float>(kPointX, x);
                        // footprint
                        R.acc(add(0.0f, posX));
                        R.s32(v0, 0x00CB0000u);
                        R.f(0, x);
                        PES6_BACK(0x9134F4u, 0x91338Cu);
                    }
                    // the line projected by the last defender's x speed over the positioning stride
                    R.u64(v0, otherSide); // footprint
                    R.u64(a0, otherSide);
                    PES6_CALL(fnLastDefender, 0x913394u);
                    uint32_t index;
                    R.u64(a0, R(v0) & 0xFFu); // footprint
                    R.s32(v1, 255u);
                    if (R(a0) == R(v1))
                    {
                        index = 1u;
                        R.s32(a1, 1u);
                    }
                    else
                    {
                        R.u64(v0, otherSide); // footprint
                        R.u64(a0, otherSide);
                        PES6_CALL(fnLastDefender, 0x9133B4u);
                        R.u64(a0, R(v0) & 0xFFu); // footprint
                        R.s32(v1, 23u);
                        const int32_t id = int32_t(R.u32(a0));
                        c->lo = uint64_t(int64_t(id / 23)), c->hi = uint64_t(int64_t(id % 23)); // div
                        index = uint32_t(id % 23);
                        R.u64(a1, c->hi);
                    }
                    const uint32_t defender = game::kMatchPlayers + index * game::kMatchPlayerSize;
                    const uint8_t stride = g.read<uint8_t>(kPositioningStride);
                    const float defenderVelX = g.read<float>(defender + offsetof(MatchPlayer, velX));
                    const float ticks = fromInt(int32_t(stride)); // (a byte: never the bltz path)
                    x = g.read<float>(kPointX);
                    const float projected = add(add(0.0f, x), mul(defenderVelX, ticks));
                    g.write<float>(kPointX, projected);
                    // z halfway between the point and the player
                    const float zSum = add(g.read<float>(kPointZ), PL(posZ));
                    const float z = g.fdiv(zSum, 2.0f);
                    g.write<float>(kPointZ, z);
                    // footprint
                    R.s32(a1, index * game::kMatchPlayerSize);
                    R.s32(a0, 0x00CB0000u);
                    R.ze32(v1, stride);
                    R.f(5, defenderVelX);
                    R.fbits(0, stride);
                    R.f(4, ticks);
                    R.f(3, x);
                    R.acc(add(0.0f, x));
                    R.f(2, PL(posZ));
                    R.f(1, zSum);
                    R.s32(v1, 0x00CB0000u);
                    R.f(0, z);
                }
            }

            // ---- the mod's replacement point (nothing by default)
            out.x = g.read<float>(kPointX);
            out.z = g.read<float>(kPointZ);
            if (ai::g_hook)
            {
                const ai::OffBallPoint before = out;
                const MatchPlayer pl = g.read<MatchPlayer>(p);
                ai::g_hook(pl, out, ai::g_hookUser);
                if (bitsOf(out.x) != bitsOf(before.x))
                    g.write<float>(kPointX, out.x);
                if (bitsOf(out.z) != bitsOf(before.z))
                    g.write<float>(kPointZ, out.z);
            }
            if (ai::g_logLeft > 0)
            {
                --ai::g_logLeft;
                std::fprintf(stderr, "[aipos] id %u phase %u pos %.0f,%.0f formation %.0f line %.0f margin %.0f near %d past %d -> %.0f,%.0f\n",
                             out.player, out.phase, PL(posX), PL(posZ), out.formationX, out.line, out.margin,
                             out.nearFocus, out.beyondLine, out.x, out.z);
            }

            // ---- 7. run = 1: run him there
            R.u64(a0, R(s2) & 0xFFu); // footprint
            R.s32(v1, 1u);
            if (run)
            {
                R.s32(v0, 0x00CB0000u); // footprint
                R.f(12, g.read<float>(kPointX));
                R.f(13, g.read<float>(kPointZ));
                R.u64(a0, R(s3));
                PES6_CALL(fnRunTo, 0x91350Cu);
                PES6_BACK(0x913514u, 0x913474u);
            }
#undef PL
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 80));
            c->f[21] = g.read<float>(sp + 4);
            SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
            c->f[20] = g.read<float>(sp + 0);
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            R.s32(spr, sp + 96u);
            c->branch_pc = 0x00913534u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x9E20D0 Pes6Ai_FormationPoint (a0 = the player; in game.ovl): the team's focus point for the player's side
        // (0xCB5328/0xCB5330[side]) and the player's formation point (0xCB531C/0xCB5320), GAME_AI.md §7.2.
        constexpr uint32_t kFocusZ = 0x00CB5330u, kFocusPrevX = 0x00CB5338u, kFocusPrevZ = 0x00CB5340u; // float[2] by side
        constexpr uint32_t kDepthCell = 0x00CB5644u, kWidthCell = 0x00CB564Eu; // u8[2][10] (stride 20): grid cells
        constexpr uint32_t kDepthBand = 0x00CAA8E8u, kDepthStep = 0x00CAA900u;  // s16 tables: depth = band[c/15] + step[c%15]
        constexpr uint32_t kWidthBand = 0x00CAA920u, kWidthStep = 0x00CAA930u;  // s16 tables: width = band[c/15] + step[c%15]
        constexpr uint32_t kFocusTable = 0x00CAA950u; // u32[8]: by restart (0x591F24)
        constexpr uint32_t kRestartSpotX = 0x00591E58u, kRestartSpotZ = 0x00591E60u; // float
        constexpr uint32_t kBallTargetX = 0x00591F1Cu, kBallTargetZ = 0x00591F20u;  // s32: where a pass is going [I]
        constexpr uint32_t kBallLandX = 0x00591F38u, kBallLandZ = 0x00591F3Cu;      // s32: 32767 = none [I]
        constexpr uint32_t kDefending = 0x00591E67u;   // u8[2] by team: the team is without the ball [I]
        constexpr uint32_t kPredictAhead = 0x005926E6u; // u8: which tick of the ball's predicted path
        constexpr uint32_t kBallPredX = 0x47Cu, kBallPredZ = 0xB7Cu; // the ball object's predicted path, float[] per tick
        constexpr uint32_t fnLeadX = 0xBBB990u, fnLeadZ = 0xBBB9C0u; // r * sin/cos(angle) >> 12

        Result formationPoint(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::FormationTuning &T = ai::formationTuning();
            const uint32_t sp = g.sp() - 80u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 80u) || !Guest::isPlainRam(p, sizeof(MatchPlayer)))
                return Result::Declined;
            static constexpr uint32_t kCases[8] = {0x9E246Cu, 0x9E2300u, 0x9E2428u, 0x9E2428u,
                                                   0x9E2344u, 0x9E2344u, 0x9E2384u, 0x9E22BCu};
            for (uint32_t i = 0; i < 8u; ++i) // (the restart table as the original reads it: any other target -> original)
                if (g.read<uint32_t>(kFocusTable + 4u * i) != kCases[i])
                    return Result::Declined;
            const uint32_t t0 = 8, t1 = 9, t2 = 10, t3 = 11; // (register numbers)
            // footprint: the prologue (frame of 80: ra, s0-s2 as quadwords, f20-f23)
            R.s32(spr, sp);
            R.s32(v1, 11u);
            g.write64(sp + 64, g.reg64(ra));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            R.u64(s1, R(a0));
            g.write<float>(sp + 12, c->f[23]);
            g.write<float>(sp + 8, c->f[22]);
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);
#define PL(field) g.read<decltype(MatchPlayer::field)>(p + offsetof(MatchPlayer, field))
            const int32_t goalDir = PL(goalDirection);
            const uint8_t side = PL(side), team = PL(team), id = PL(id);
            const float dir = fromInt(goalDir);
            const uint32_t sideOff = uint32_t(side) << 2;

            // ---- the formation slot: two cells of the 7 x 15 grid (depth, width) for outfield player (id - 2) % 11
            const int32_t slotIndex = (int32_t(id) - 2) % 11;
            const uint32_t idx = uint32_t(slotIndex) & 0xFFu;
            const uint32_t widthCell = g.read<uint8_t>(kWidthCell + team * 20u + idx);
            const uint32_t depthCell = g.read<uint8_t>(kDepthCell + team * 20u + idx);
            const int32_t widthZ = int32_t(g.read<int16_t>(kWidthBand + 2u * (widthCell / 15u))) +
                                   g.read<int16_t>(kWidthStep + 2u * (widthCell % 15u));
            const int32_t depthBand = g.read<int16_t>(kDepthBand + 2u * (depthCell / 15u));
            const int32_t depthBack = depthBand + g.read<int16_t>(kDepthStep + 2u * (depthCell % 15u));
            const uint32_t fwdCell = depthCell + uint32_t(T.depthSlideCells);
            const int32_t fwdBand = g.read<int16_t>(kDepthBand + 2u * ((fwdCell / 15u) & 0xFFu));
            const int32_t depthFwd = fwdBand + g.read<int16_t>(kDepthStep + 2u * ((fwdCell % 15u) & 0xFFu));
            const int32_t shift = T.lateralShift;
            const float zLow = fromInt(widthZ - shift), zHigh = fromInt(widthZ + shift);   // f21, f20
            const float xBack = fromInt(depthBack), xFwd = fromInt(depthFwd);             // f23, f22
            const uint8_t restart = g.read<uint8_t>(game::kSetPiece);
            // footprint: the slot's registers (the magic /15 multiplies end under the last div)
            R.s32(a1, uint32_t(goalDir));
            R.ze32(s0, side);
            R.ze32(a3, team);
            R.fbits(0, uint32_t(goalDir));
            R.f(4, dir);
            R.s32(t1, widthCell);
            R.u64(t3, widthCell % 15u);
            R.s32(t2, uint32_t(depthBand));
            R.s32(t0, uint32_t(fwdBand));
            R.s32(t1, fwdCell);
            R.s32(a2, 15u);
            R.f(21, zLow);
            R.f(20, zHigh);
            R.f(23, xBack);
            R.fbits(1, uint32_t(widthZ - shift));
            c->lo = uint64_t(int64_t(int32_t(fwdCell) / 15)), c->hi = uint64_t(int64_t(int32_t(fwdCell) % 15));
            R.s32(a1, ((fwdCell % 15u) & 0xFFu) << 1);
            R.ze32(a0, restart);
            R.s32(v1, uint32_t(depthFwd));
            R.fbits(0, uint32_t(depthFwd));
            R.f(22, xFwd);
            R.u64(at, restart < 8u ? 1u : 0u);
            uint32_t label = 0x9E2344u; // (restarts >= 8: the ball's position)
            if (restart < 8u)
            {
                label = kCases[restart];
                R.s32(a0, kFocusTable); // footprint
                R.s32(v1, label);
            }

            // ---- the team's focus point for this side
            const uint32_t focusX = kFocusX + sideOff, focusZ = kFocusZ + sideOff;
            const uint32_t ballPtr = g.read<uint32_t>(g.reg(28) - 32252u); // (gp-32252: the ball)
            bool smooth = true; // the restarts' focus points are taken as they are
            if (label == 0x9E22BCu) // kick-off, goal, half time: a quarter of the pitch back in the own half
            {
                const float x = mul(T.kickoffFocusX, dir);
                g.write<float>(focusX, x);
                g.write<uint32_t>(focusZ, 0u);
                // footprint
                R.u64(a1, 0xFFFFFFFFC5D26400ull);
                R.s32(a0, sideOff);
                R.s32(v1, focusZ);
                R.f(0, x);
                smooth = false;
            }
            else if (label == 0x9E2300u || label == 0x9E2428u) // free kicks, throw-ins: the restart's spot
            {
                const float x = g.read<float>(kRestartSpotX), z = g.read<float>(kRestartSpotZ);
                g.write<float>(focusX, x);
                g.write<float>(focusZ, z);
                // footprint
                R.s32(a1, focusX);
                R.s32(a0, kFocusZ);
                R.s32(v1, focusZ);
                R.f(1, x);
                R.f(0, z);
                smooth = false;
            }
            else if (label == 0x9E2344u) // goal kicks and the rest: the ball
            {
                const float x = g.read<float>(ballPtr + 0x10u), z = g.read<float>(ballPtr + 0x18u);
                g.write<float>(focusX, x);
                g.write<float>(focusZ, z);
                // footprint
                R.s32(a1, ballPtr);
                R.s32(a0, sideOff);
                R.s32(v1, focusZ);
                R.f(0, z);
                smooth = false;
            }
            else if (label == 0x9E2384u) // corner: towards the ball's corner
            {
                const float bx = g.read<float>(ballPtr + 0x10u);
                const float sx = fromInt(bx < 0.0f ? -1 : 1);
                const float x = mul(T.cornerFocusX, sx);
                g.write<float>(focusX, x);
                const float bz = g.read<float>(ballPtr + 0x18u);
                const bool zNeg = bz < 0.0f;
                const float sz = fromInt(zNeg ? -1 : 1);
                const float z = mul(T.cornerFocusZ, sz);
                g.write<float>(focusZ, z);
                // footprint
                R.s32(a2, ballPtr);
                R.f(2, sx);
                R.u64(a1, 0x45128000u);
                R.s32(a0, sideOff);
                R.s32(v1, focusZ);
                R.f(1, sz);
                R.f(0, z);
                R.fcc(zNeg);
                smooth = false;
            }
            else // in play
            {
                R.s32(t0, ballPtr); // footprint
                R.s32(a1, 1u);
                const uint16_t ballAction = g.read<uint16_t>(ballPtr + 0x84u);
                R.ze32(v1, ballAction);
                if (ballAction == 1u) // a pass under way: where it goes (a defending team 1536 back from it)
                {
                    const uint8_t defending = g.read<uint8_t>(kDefending + team);
                    R.ze32(v1, defending); // footprint
                    const float tx = fromInt(g.read<int32_t>(kBallTargetX));
                    const float tz = fromInt(g.read<int32_t>(kBallTargetZ));
                    if (defending == 1u)
                    {
                        const float x = sub(add(0.0f, tx), mul(T.defendingFocusBack, dir));
                        g.write<float>(focusX, x);
                        g.write<float>(focusZ, tz);
                        // footprint
                        R.s32(a0, sideOff);
                        R.s32(v1, focusZ);
                        R.f(0, tz);
                        R.f(1, x);
                        R.f(2, tx);
                        R.fbits(3, 0x44C00000u);
                        R.acc(add(0.0f, tx));
                    }
                    else
                    {
                        g.write<float>(focusX, tx);
                        g.write<float>(focusZ, tz);
                        // footprint
                        R.s32(a0, kFocusZ);
                        R.s32(a1, focusX);
                        R.s32(v1, focusZ);
                        R.f(1, tx);
                        R.f(0, tz);
                    }
                }
                else
                {
                    const int32_t landX = g.read<int32_t>(kBallLandX);
                    R.s32(v1, uint32_t(landX)); // footprint
                    R.s32(a0, 32767u);
                    if (landX != 32767) // a ball in the air: where it lands
                    {
                        const float x = fromInt(landX), z = fromInt(g.read<int32_t>(kBallLandZ));
                        g.write<float>(focusX, x);
                        g.write<float>(focusZ, z);
                        // footprint
                        R.s32(a1, focusX);
                        R.s32(a0, kFocusZ);
                        R.s32(v1, focusZ);
                        R.f(0, z);
                        PES6_BACK(0x9E2A00u, 0x9E262Cu);
                    }
                    else
                    {
                        const uint8_t owner = g.read<uint8_t>(game::kMatchFeetOwner);
                        R.ze32(v1, owner); // footprint
                        if (owner == 0u) // a loose ball: k ticks along its predicted path
                        {
                            const uint8_t k = g.read<uint8_t>(kPredictAhead);
                            const float x = g.read<float>(ballPtr + 4u * k + kBallPredX);
                            const float z = g.read<float>(ballPtr + 4u * k + kBallPredZ);
                            g.write<float>(focusX, x);
                            g.write<float>(focusZ, z);
                            // footprint
                            R.ze32(a2, k);
                            R.s32(a1, ballPtr + 4u * k);
                            R.s32(a0, sideOff);
                            R.s32(v1, focusZ);
                            R.f(0, z);
                            PES6_BACK(0x9E2A4Cu, 0x9E262Cu);
                        }
                        else // the ball at a player's feet: ahead of him by his speed / 4 + 1024 along his heading
                        {
                            uint32_t index = 1u;
                            R.u64(v1, owner); // footprint
                            R.s32(v0, 255u);
                            if (owner != 255u)
                            {
                                R.s32(v0, 23u);
                                c->lo = uint64_t(int64_t(owner / 23u)), c->hi = uint64_t(int64_t(owner % 23u));
                                index = owner % 23u;
                                R.u64(a1, c->hi);
                            }
                            const uint32_t carrier = game::kMatchPlayers + index * game::kMatchPlayerSize;
                            R.s32(s2, carrier); // footprint
                            const int32_t speed = g.read<int32_t>(carrier + offsetof(MatchPlayer, speed));
                            const int32_t quarter = speed / 4; // (sra with the rounding of a signed divide)
                            R.s32(v0, uint32_t(quarter));
                            R.s32(v1, uint32_t(speed));
                            const uint16_t heading = g.read<uint16_t>(carrier + offsetof(MatchPlayer, heading));
                            R.ze32(a0, heading);
                            R.s32(a1, uint32_t(quarter + T.carrierLeadBase));
                            PES6_CALL(fnLeadX, 0x9E25B4u);
                            const float leadX = fromInt(int32_t(R.u32(v0)));
                            const float x = add(g.read<float>(carrier + offsetof(MatchPlayer, posX)), leadX);
                            g.write<float>(focusX, x);
                            const int32_t speed2 = g.read<int32_t>(carrier + offsetof(MatchPlayer, speed));
                            const int32_t quarter2 = speed2 / 4;
                            // footprint
                            R.f(1, leadX);
                            R.f(0, x);
                            R.s32(v1, uint32_t(speed2));
                            R.s32(v0, uint32_t(quarter2));
                            R.ze32(a0, g.read<uint16_t>(carrier + offsetof(MatchPlayer, heading)));
                            R.s32(a1, uint32_t(quarter2 + T.carrierLeadBase));
                            PES6_CALL(fnLeadZ, 0x9E25FCu);
                            const float leadZ = fromInt(int32_t(R.u32(v0)));
                            const float z = add(g.read<float>(carrier + offsetof(MatchPlayer, posZ)), leadZ);
                            g.write<float>(focusZ, z);
                            // footprint
                            R.f(1, leadZ);
                            R.f(0, z);
                            R.s32(a0, sideOff);
                            R.s32(v1, focusZ);
                        }
                    }
                }
            }
            if (smooth)
            {
                // ---- a focus that moved less than 1536 since the last time stays where it was
                float prev = g.read<float>(kFocusPrevX + sideOff);
                float off = sabs(sub(g.read<float>(focusX), prev));
                bool keep = off < T.focusStick;
                if (keep)
                    g.write<float>(focusX, prev);
                prev = g.read<float>(kFocusPrevZ + sideOff);
                off = sabs(sub(g.read<float>(focusZ), prev));
                keep = off < T.focusStick;
                // footprint
                R.s32(a2, sideOff);
                R.s32(a1, kFocusPrevZ + sideOff);
                R.s32(a0, focusZ);
                R.s32(v1, 0x44C00000u);
                R.fbits(0, 0x44C00000u);
                R.f(1, prev);
                R.f(2, off);
                R.fcc(keep);
                if (keep)
                    g.write<float>(focusZ, prev);
            }
            // ---- the focus kept on the pitch
            {
                const float fx = g.read<float>(focusX);
                const float ax = sabs(fx);
                const bool inside = ax <= T.focusMaxX;
                // footprint
                R.s32(a0, focusX);
                R.u64(v1, 0x46526400u);
                R.f(1, fx);
                R.f(2, ax);
                R.fbits(0, 0x46526400u);
                R.fcc(inside);
                if (!inside)
                {
                    const bool neg = fx < 0.0f;
                    const float s = fromInt(neg ? -1 : 1);
                    const float x = mul(T.focusMaxX, s);
                    g.write<float>(focusX, x);
                    R.f(1, s); // footprint
                    R.f(0, x);
                    R.fcc(neg);
                }
                const float fz = g.read<float>(focusZ);
                const float az = sabs(fz);
                const bool insideZ = az <= T.focusMaxZ;
                // footprint
                R.s32(a0, focusZ);
                R.u64(v1, 0x46086400u);
                R.f(1, fz);
                R.f(2, az);
                R.fbits(0, 0x46086400u);
                R.fcc(insideZ);
                if (!insideZ)
                {
                    const bool neg = fz < 0.0f;
                    const float s = fromInt(neg ? -1 : 1);
                    const float z = mul(T.focusMaxZ, s);
                    g.write<float>(focusZ, z);
                    R.f(1, s); // footprint
                    R.f(0, z);
                    R.fcc(neg);
                }
            }
            // ---- remembered for the next time
            const float fx = g.read<float>(focusX);
            g.write<float>(kFocusPrevX + sideOff, fx);
            const float fz = g.read<float>(focusZ);
            g.write<float>(kFocusPrevZ + sideOff, fz);

            // ---- the point: x slides between the slot's back and forward depth with the focus along the pitch,
            //      z between width -/+ shift with the focus across it (the grid is side 0's: side 1 mirrored)
            const float q = g.fdiv(mul(30.0f, fx), T.focusNormX); // -30..30
            const float sz20 = mul(20.0f, fz);
            float x, z, qq, wFwd, wBack, rz, f2last;
            if (side != 0u)
            {
                qq = -q;
                wBack = sub(30.0f, qq);                      // f5
                rz = g.fdiv(sz20, T.focusNormZ);             // f1
                wFwd = add(30.0f, qq);                       // f2
                const float acc1 = mul(xFwd, wFwd);
                x = g.fdiv(-add(acc1, mul(xBack, wBack)), 60.0f);
                const float wHigh = add(20.0f, rz), wLow = sub(20.0f, rz);
                const float acc2 = mul(zHigh, wLow);
                z = g.fdiv(-add(acc2, mul(zLow, wHigh)), 40.0f);
                R.acc(acc2); // footprint
                f2last = wHigh;
                R.f(6, qq);
            }
            else
            {
                qq = q;
                rz = g.fdiv(-sz20, T.focusNormZ);
                wFwd = add(30.0f, qq);
                wBack = sub(30.0f, qq);
                const float acc1 = mul(xFwd, wFwd);
                x = g.fdiv(add(acc1, mul(xBack, wBack)), 60.0f);
                const float wHigh = add(20.0f, rz), wLow = sub(20.0f, rz);
                const float acc2 = mul(zHigh, wLow);
                z = g.fdiv(add(acc2, mul(zLow, wHigh)), 40.0f);
                R.acc(acc2); // footprint
                f2last = wHigh;
                R.f(6, qq);
            }
            // footprint (the interpolation's registers)
            R.s32(a3, sideOff);
            R.s32(a0, focusX);
            R.s32(v1, focusZ);
            R.s32(a1, 0x42200000u);
            R.u64(a2, 0x46286400u);
            R.fbits(7, 0x41F00000u); // 30
            R.f(5, wBack);
            R.fbits(3, 0x41A00000u); // 20
            R.f(4, x);
            R.f(2, f2last);
            R.fbits(0, 0x42200000u); // 40
            R.f(1, z);
            // ---- kept on the pitch
            {
                const float lowX = -T.maxX;
                const bool under = x < lowX;
                R.u64(v1, 0xFFFFFFFFC6506400ull); // footprint
                R.f(0, lowX);
                R.fcc(under);
                if (under)
                    x = lowX;
                else
                {
                    const bool within = x <= T.maxX;
                    R.u64(v1, 0x46506400u); // footprint
                    R.f(0, T.maxX);
                    R.fcc(within);
                    if (!within)
                        x = T.maxX;
                }
                const bool withinZ = z <= T.maxZ;
                R.u64(v1, 0x46066400u); // footprint
                R.f(0, T.maxZ);
                R.fcc(withinZ);
                if (!withinZ)
                    z = T.maxZ;
                else
                {
                    const float lowZ = -T.maxZ;
                    const bool underZ = z < lowZ;
                    R.u64(v1, 0xFFFFFFFFC6066400ull); // footprint
                    R.f(0, lowZ);
                    R.fcc(underZ);
                    if (underZ)
                        z = lowZ;
                }
                R.f(4, x); // footprint
                R.f(1, z);
            }
            g.write<float>(kPointX, x);
            g.write<float>(kPointZ, z);
            R.s32(a0, 0x00CB0000u); // footprint
            R.s32(v1, 0x00CB0000u);
#undef PL
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 64));
            c->f[23] = g.read<float>(sp + 12);
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
            c->f[22] = g.read<float>(sp + 8);
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            c->f[21] = g.read<float>(sp + 4);
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            c->f[20] = g.read<float>(sp + 0);
            R.s32(spr, sp + 80u);
            c->branch_pc = 0x009E2A74u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x912530 Pes6Ai_DefensivePoint (a0 = the player, a1 = run): where a CPU player stands when his team is
        // without the ball (decision 36; 0x96F290 when 0x591E67[team] is set). GAME_AI.md §7.4.
        constexpr uint32_t kDefRoleTable = 0x0092E390u;  // u32[33]: roles 8..40 -> the squeeze factor's label
        constexpr uint32_t kDefAdjTable = 0x0092E310u;   // u32[29]: roles 0..28 -> the role adjuster's label
        constexpr uint32_t kSqueezeClock = 0x00CB5300u;  // u8: the ticks the squeeze has been building [I]
        constexpr uint32_t kSqueezeRate = 0x005926E4u;   // u8[7]: +0 roles < 10, +3 roles 10..23, +6 roles >= 24
        constexpr uint32_t kSqueezeTable = 0x005926DCu;  // u8[]: by 3 x (100 - the team's value) when that is < 33
        constexpr uint32_t kTeamTactics = 0x005A216Fu, kTeamTactics2 = 0x005A2183u, kTeamTacticsStride = 360u; // [?]
        constexpr uint32_t kOwnLineZ = 0x00CB530Eu;      // s16[2] by side: the line the point is pulled back to [?]
        constexpr uint32_t kOwnLinePull = 0x00CB530Bu;   // u8[2] by team: the pull towards it, in percent [?]
        constexpr uint32_t kSideCpuMode = 0x00591BBCu;   // u8: < 3 halves the pull of a CPU-kept player [?]
        constexpr uint32_t fnTicks = 0x2AE670u;          // n scaled by the tick length (PAL: n / 1.2)
        constexpr uint32_t fnTeamValue = 0x290B80u;      // a team table lookup [?]
        constexpr uint32_t fnPlayInOwnHalf = 0x98F7E0u;  // (own line + the ball) / 2 in the own half [I]
        struct DefLabel
        {
            uint32_t label, value; // a factor's bits or an adjuster's function
        };
        constexpr DefLabel kDefFactors[] = {{0x912660u, 0x41900000u}, {0x912670u, 0x41B00000u}, {0x912680u, 0x41D00000u},
                                            {0x912690u, 0x42100000u}};
        constexpr uint32_t kDefFactorDefault = 0x42180000u; // 38
        constexpr DefLabel kDefAdjusters[] = {{0x912A60u, 0x976280u}, {0x912A70u, 0x9777B0u}, {0x912A80u, 0x977330u},
                                              {0x912A90u, 0x976CA0u}, {0x912AA0u, 0x974510u}, {0x912AB0u, 0x974B50u},
                                              {0x912AC0u, 0x974290u}};
        uint32_t defLookup(const DefLabel *t, size_t n, uint32_t label)
        {
            for (size_t i = 0; i < n; ++i)
                if (t[i].label == label)
                    return t[i].value;
            return 0;
        }

        Result defensivePoint(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::DefensiveTuning &T = ai::defensiveTuning();
            const uint32_t sp = g.sp() - 80u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 80u) || !Guest::isPlainRam(p, sizeof(MatchPlayer)))
                return Result::Declined;
            for (uint32_t i = 0; i < 33u; ++i)
                if (!defLookup(kDefFactors, 4, g.read<uint32_t>(kDefRoleTable + 4u * i)))
                    return Result::Declined;
            for (uint32_t i = 0; i < 29u; ++i)
                if (!defLookup(kDefAdjusters, 7, g.read<uint32_t>(kDefAdjTable + 4u * i)))
                    return Result::Declined;
#define PL(field) g.read<decltype(MatchPlayer::field)>(p + offsetof(MatchPlayer, field))
            const uint8_t side = PL(side), team = PL(team);
            const uint32_t sideOff = uint32_t(side) << 2;
            // footprint: the prologue (frame of 80: ra, s0-s2 as quadwords, f20-f23)
            R.s32(spr, sp);
            g.write64(sp + 64, g.reg64(ra));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            R.u64(s2, R(a0));
            g.write128(sp + 16, g.reg128(s0));
            R.u64(s1, R(a1));
            g.write<float>(sp + 12, c->f[23]);
            g.write<float>(sp + 8, c->f[22]);
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);
            const bool run = (R(s1) & 0xFFu) == 1u;

            // ---- 1. the formation point, pulled back towards the own line by 20 - 5 x level percent
            PES6_CALL(fnFormationPoint, 0x912558u);
            const int32_t goalDir = PL(goalDirection);
            const float dir = fromInt(goalDir);
            g.write<float>(kPointDir, dir);
            const uint8_t level = g.read<uint8_t>(kTeamPullLevel + team);
            const float levelF = fromInt(level); // (a byte: never the bltzl path)
            const float base = add(0.0f, T.pullBase);
            float pull = sub(base, mul(T.pullPerLevel, levelF));
            const uint8_t kept = PL(controlState);
            R.s32(a0, uint32_t(goalDir)); // footprint
            R.s32(v1, kTeamPullLevel);
            R.ze32(v0, level);
            R.fbits(0, 0u);
            R.f(3, levelF);
            R.fbits(2, 0x40A00000u); // 5
            R.fbits(1, 0x41A00000u); // 20
            R.acc(base);
            R.ze32(v1, kept);
            R.s32(v0, 1u);
            if (kept == 1u) // a player kept by the CPU: half the pull while 0x591BBC < 3
            {
                const uint8_t mode = g.read<uint8_t>(kSideCpuMode);
                const bool halve = mode < 3u;
                R.ze32(v0, mode); // footprint
                R.u64(at, halve ? 1u : 0u);
                if (halve)
                {
                    pull = g.fdiv(pull, 2.0f);
                    R.s32(v0, 0x40000000u); // footprint
                    R.fbits(0, 0x40000000u);
                }
            }
            const float ownLine = g.read<float>(kSideLineX + sideOff);
            // footprint
            R.ze32(a0, side);
            R.s32(v1, kSideLineX);
            R.s32(v0, kSideLineX + sideOff);
            R.f(12, g.read<float>(kPointX));
            R.f(13, ownLine);
            R.f(14, pull);
            PES6_CALL(fnLerpPercent, 0x912620u);
            g.write<float>(kPointX, c->f[0]);

            // ---- 2. the squeeze factor by role (18..38) and the squeeze time (capped at 768 ticks)
            const uint8_t role = PL(formationRole);
            R.ze32(a0, role); // footprint
            R.s32(v0, uint32_t(role) - 8u);
            const bool inTable = R(v0) < 33u;
            R.u64(at, inTable ? 1u : 0u);
            uint32_t factorBits = kDefFactorDefault;
            if (inTable)
            {
                const uint32_t label = g.read<uint32_t>(kDefRoleTable + 4u * (role - 8u));
                factorBits = defLookup(kDefFactors, 4, label);
                R.s32(v1, kDefRoleTable); // footprint
            }
            const int k = factorBits == 0x41900000u ? 3 : factorBits == 0x41B00000u ? 2 : factorBits == 0x41D00000u ? 1
                        : factorBits == 0x42100000u ? 0 : 4;
            const float factor = T.roleSqueeze[k];
            R.s32(v0, factorBits); // footprint
            R.f(20, factor);
            const bool attackers = role >= 24u;
            R.u64(at, attackers ? 0u : 1u);
            const uint32_t rateOff = attackers ? 6u : role < 10u ? 0u : 3u;
            if (!attackers)
                R.u64(v0, role < 10u ? 1u : 0u); // footprint (slti)
            const uint8_t clock = g.read<uint8_t>(kSqueezeClock), rate = g.read<uint8_t>(kSqueezeRate + rateOff);
            const int64_t product = int64_t(int32_t(clock)) * int64_t(int32_t(rate));
            // footprint (mult s0, v1, v0)
            R.ze32(v1, clock);
            R.ze32(v0, rate);
            c->lo = uint64_t(int64_t(int32_t(product))), c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            R.s32(s0, uint32_t(product));
            if (attackers)
                PES6_BACK(0x912BECu, 0x9126ECu);
            R.s32(a0, 768u);
            PES6_CALL(fnTicks, 0x9126ECu);
            R.u64(at, R(v0) < R(s0) ? 1u : 0u); // sltu (64-bit)
            if (R(at) != 0u)
            {
                R.s32(a0, 768u);
                PES6_CALL(fnTicks, 0x912700u);
                R.u64(s0, R(v0));
            }
            // the team's value (0x290B80) adds to it: from a table under 33, else scaled by the tick
            const uint32_t tac = kTeamTactics + team * kTeamTacticsStride, tac2 = kTeamTactics2 + team * kTeamTacticsStride;
            auto teamValueArgs = [&]() {
                const uint8_t b1 = g.read<uint8_t>(tac), b2 = g.read<uint8_t>(tac2);
                // footprint
                R.s32(a1, team * 15u);
                R.s32(a0, team * kTeamTacticsStride);
                R.s32(v1, tac);
                R.s32(v0, tac2);
                R.ze32(v1, b1);
                R.ze32(a1, b2);
                R.s32(v0, b1 + 33u);
                R.u64(a0, (b1 + 33u) & 0xFFu);
            };
            teamValueArgs();
            PES6_CALL(fnTeamValue, 0x912748u);
            uint32_t inv = 100u - (R.u32(v0) & 0xFFu);
            R.u64(v1, R(v0) & 0xFFu); // footprint
            R.s32(v0, 100u);
            R.s32(v1, inv);
            R.s32(v0, inv * 3u);
            const bool fromTable = int32_t(inv * 3u) < 33;
            R.u64(at, fromTable ? 1u : 0u);
            uint32_t extra;
            if (fromTable)
            {
                teamValueArgs();
                PES6_CALL(fnTeamValue, 0x9127ACu);
                inv = 100u - (R.u32(v0) & 0xFFu);
                extra = g.read<uint8_t>(kSqueezeTable + inv * 3u);
                // footprint
                R.u64(v1, R(v0) & 0xFFu);
                R.s32(a0, inv);
                R.s32(v1, inv * 3u);
                R.s32(v0, extra);
            }
            else
            {
                teamValueArgs();
                PES6_CALL(fnTeamValue, 0x912814u);
                inv = 100u - (R.u32(v0) & 0xFFu);
                // footprint
                R.u64(v1, R(v0) & 0xFFu);
                R.s32(v1, inv);
                R.s32(v0, inv << 1);
                R.s32(a0, inv * 3u);
                PES6_CALL(fnTicks, 0x91282Cu);
                extra = R.u32(v0);
            }
            R.s32(s0, R.u32(s0) + extra);
            R.s32(a0, 768u);
            PES6_CALL(fnTicks, 0x912838u);
            R.u64(at, R(v0) < R(s0) ? 1u : 0u);
            if (R(at) != 0u)
            {
                R.s32(a0, 768u);
                PES6_CALL(fnTicks, 0x91284Cu);
                R.u64(s0, R(v0));
            }
            const uint32_t squeeze = R.u32(s0);

            // ---- 3. z squeezed towards the focus: by |dz| / (2048 - squeeze) percent
            float focusZ = g.read<float>(kFocusZ + sideOff);
            R.s32(v1, sideOff); // footprint
            R.s32(v0, kFocusZ + sideOff);
            R.f(22, focusZ);
            R.u64(a0, R(s2));
            PES6_CALL(fnPlayInOwnHalf, 0x912870u);
            if (R(v0) != 0u) // the play in the own half: the focus's z towards the middle, the deeper the ball the more
            {
                const uint32_t ballPtr = g.read<uint32_t>(g.reg(28) - 32252u);
                const float bx = g.read<float>(ballPtr + 0x10u);
                float ab = sabs(bx);
                R.s32(v0, ballPtr); // footprint
                R.f(1, bx);
                R.f(2, ab);
                bool le = ab <= T.deepZone[0];
                R.u64(v0, 0x46106400u);
                R.fbits(0, 0x46106400u);
                R.fcc(le);
                uint32_t site = 0, back = 0;
                float div = 0.0f;
                if (!le)
                    site = 0x912C28u, back = 0x912C30u, div = T.deepDiv[0];
                else
                {
                    le = ab <= T.deepZone[1];
                    R.u64(v0, 0x460C42ABu); // footprint
                    R.fbits(0, 0x460C42ABu);
                    R.fcc(le);
                    if (!le)
                        site = 0x912C6Cu, back = 0x912C74u, div = T.deepDiv[1];
                    else
                    {
                        le = ab <= T.deepZone[2];
                        R.u64(v0, 0x45D26400u); // footprint
                        R.fbits(0, 0x45D26400u);
                        R.fcc(le);
                        if (!le)
                            site = 0x91290Cu, div = T.deepDiv[2];
                    }
                }
                if (site)
                {
                    const float t = g.fdiv(sub(ab, T.deepZone[2]), div);
                    // footprint
                    if (site != 0x91290Cu)
                    {
                        R.u64(v1, 0x45D26400u);
                        R.s32(v0, site == 0x912C28u ? 0x42800000u : 0x43000000u);
                        R.f(1, sub(ab, T.deepZone[2]));
                        R.f(0, div);
                    }
                    else
                    {
                        R.s32(v0, 0x43800000u);
                        R.f(1, sub(ab, T.deepZone[2]));
                        R.f(0, div);
                    }
                    R.f(14, t);
                    R.f(13, 0.0f);
                    R.f(12, focusZ);
                    PES6_CALL(fnLerpPercent, site);
                    focusZ = c->f[0];
                    R.f(22, focusZ);
                    if (back)
                        PES6_BACK(back, 0x912918u);
                }
            }
            {
                const float z = g.read<float>(kPointZ);
                const float dz = sabs(sub(focusZ, z));
                R.s32(v0, 0x00CB0000u); // footprint
                R.f(0, sub(focusZ, z));
                R.f(23, dz);
                R.s32(a0, 2048u);
                PES6_CALL(fnTicks, 0x912928u);
                const uint32_t room = R.u32(v0) - squeeze; // (unsigned to float)
                R.s32(v0, room); // footprint
                float roomF;
                if (int32_t(room) < 0)
                {
                    R.s32(v1, room >> 1);
                    R.u64(v0, R(v0) & 1u);
                    R.u64(v1, R(v1) | R(v0));
                    R.fbits(0, R.u32(v1));
                    const float half = fromInt(int32_t(R.u32(v1)));
                    roomF = add(half, half);
                }
                else
                {
                    R.fbits(0, room);
                    roomF = fromInt(int32_t(room));
                }
                const float t = g.fdiv(dz, roomF);
                R.f(0, roomF); // footprint
                R.f(14, t);
                R.s32(v0, 0x00CB0000u);
                R.f(12, g.read<float>(kPointZ));
                R.f(13, focusZ);
                PES6_CALL(fnLerpPercent, 0x912974u);
                g.write<float>(kPointZ, c->f[0]);
            }

            // ---- 4. the play in the own half: x drops towards the own goal line by factor / 2 percent (focus deep)
            //      or factor x |focus x| / 13465
            R.s32(v0, 0x00CB0000u); // footprint
            R.u64(a0, R(s2));
            PES6_CALL(fnPlayInOwnHalf, 0x912984u);
            if (R(v0) != 0u)
            {
                const float fx = g.read<float>(kFocusX + sideOff);
                const float ax = sabs(fx);
                const bool shallow = ax <= T.deepZone[2];
                // footprint
                R.s32(v1, sideOff);
                R.s32(v0, kFocusX + sideOff);
                R.f(1, fx);
                R.f(2, ax);
                R.u64(v0, 0x45D26400u);
                R.fbits(0, 0x45D26400u);
                R.fcc(shallow);
                const float d = g.read<float>(kPointDir);
                const float goalLine = -T.goalLineX;
                float t;
                uint32_t site;
                if (!shallow)
                {
                    t = g.fdiv(factor, 2.0f);
                    site = 0x9129FCu;
                    // footprint
                    R.s32(a0, 0x40000000u);
                    R.s32(v1, 0x00CB0000u);
                    R.fbits(0, 0x40000000u);
                    R.u64(v0, 0xFFFFFFFFC6526400ull);
                    R.f(2, goalLine);
                    R.f(1, d);
                }
                else
                {
                    const float scaled = mul(factor, ax);
                    t = g.fdiv(scaled, T.goalLineX);
                    site = 0x912A4Cu;
                    // footprint
                    R.f(0, ax);
                    R.f(1, scaled);
                    R.u64(a1, 0xFFFFFFFFC6526400ull);
                    R.u64(a0, 0x46526400u);
                    R.s32(v1, 0x00CB0000u);
                    R.fbits(0, 0x46526400u);
                    R.f(2, d);
                    R.f(3, goalLine);
                }
                R.s32(v0, 0x00CB0000u); // footprint
                R.f(14, t);
                R.f(12, g.read<float>(kPointX));
                R.f(13, mul(goalLine, d));
                PES6_CALL(fnLerpPercent, site);
                g.write<float>(kPointX, c->f[0]);
                R.s32(v1, 0x00CB0000u); // footprint
            }

            // ---- 5. the role adjuster (roles 0..28; the rest 0x976280), then 0x922120
            {
                const uint8_t r = PL(formationRole);
                R.ze32(v1, r); // footprint
                const bool inAdj = r < 29u;
                R.u64(at, inAdj ? 1u : 0u);
                uint32_t label = 0x912A60u;
                if (!inAdj)
                    PES6_BACK(0x912C84u, 0x912A60u);
                else
                {
                    label = g.read<uint32_t>(kDefAdjTable + 4u * r);
                    R.s32(a0, kDefAdjTable); // footprint
                    R.s32(v1, label);
                }
                R.u64(a0, R(s2));
                PES6_CALL(defLookup(kDefAdjusters, 7, label), label);
                R.u64(a0, R(s2));
                PES6_CALL(fnLateral, 0x912ACCu);
            }

            // ---- 6. not deeper than 11545 either way, not past the opponents' line start, and pulled back to the own
            //      line 0xCB530E by 0xCB530B[team] percent when in front of it
            {
                float x = g.read<float>(kPointX);
                const float ax = sabs(x);
                const bool within = ax <= T.maxX;
                // footprint
                R.u64(v1, 0x46346400u);
                R.f(1, x);
                R.f(2, ax);
                R.fbits(0, 0x46346400u);
                R.fcc(within);
                if (!within)
                {
                    const bool neg = x < 0.0f;
                    const float s = fromInt(neg ? -1 : 1);
                    x = mul(T.maxX, s);
                    g.write<float>(kPointX, x);
                    // footprint
                    R.fcc(neg);
                    R.f(1, s);
                    R.u64(a0, 0x46346400u);
                    R.s32(v1, 0x00CB0000u);
                    R.f(0, x);
                }
            }
            const uint32_t otherSide = side ^ 1u;
            {
                const float d = g.read<float>(kPointDir);
                const float x = g.read<float>(kPointX);
                const float line = g.read<float>(kSideLineX + 4u * otherSide);
                const float pointAhead = mul(x, d), lineAhead = mul(d, line);
                const bool past = lineAhead < pointAhead;
                // footprint
                R.s32(a0, kSideLineX);
                R.ze32(a1, side);
                R.s32(v1, kSideLineX + 4u * otherSide);
                R.f(21, line);
                R.f(0, pointAhead);
                R.f(1, lineAhead);
                R.fcc(past);
                if (past)
                {
                    g.write<float>(kPointX, line);
                    R.s32(v1, 0x00CB0000u); // footprint
                    PES6_BACK(0x912CACu, 0x912B7Cu);
                }
            }
            {
                const float d = g.read<float>(kPointDir);
                const float x = g.read<float>(kPointX);
                const int16_t own = g.read<int16_t>(kOwnLineZ + 2u * side);
                const float ownF = fromInt(own);
                const float pointAhead = mul(x, d), ownAhead = mul(ownF, d);
                const bool inFront = pointAhead < ownAhead;
                // footprint
                R.s32(a0, kOwnLineZ);
                R.ze32(a1, side);
                R.f(2, d);
                R.f(12, x);
                R.f(1, pointAhead);
                R.fbits(0, uint32_t(int32_t(own)));
                R.f(13, ownF);
                R.f(0, ownAhead);
                R.fcc(inFront);
                R.s32(v1, uint32_t(int32_t(own)));
                if (inFront)
                {
                    const uint8_t pct = g.read<uint8_t>(kOwnLinePull + team);
                    const float pctF = fromInt(pct); // (a byte: never the bltzl path)
                    // footprint
                    R.ze32(v1, team);
                    R.s32(v0, 0x00CB0000u + 21259u + team);
                    R.ze32(v0, pct);
                    R.fbits(0, pct);
                    R.f(14, pctF);
                    PES6_CALL(fnLerpPercent, 0x912CF0u);
                    g.write<float>(kPointX, c->f[0]);
                    R.s32(v1, 0x00CB0000u); // footprint
                    PES6_BACK(0x912CFCu, 0x912BC4u);
                }
            }
            // ---- the mod's replacement point (nothing by default)
            if (ai::g_hook)
            {
                ai::OffBallPoint out{};
                out.player = PL(id);
                out.phase = PL(teamPhase);
                out.defending = true;
                out.x = g.read<float>(kPointX);
                out.z = g.read<float>(kPointZ);
                const ai::OffBallPoint before = out;
                const MatchPlayer pl = g.read<MatchPlayer>(p);
                ai::g_hook(pl, out, ai::g_hookUser);
                if (bitsOf(out.x) != bitsOf(before.x))
                    g.write<float>(kPointX, out.x);
                if (bitsOf(out.z) != bitsOf(before.z))
                    g.write<float>(kPointZ, out.z);
            }
            // ---- 7. run = 1: run him there
            R.u64(a0, R(s1) & 0xFFu); // footprint
            R.s32(v1, 1u);
            if (run)
            {
                R.s32(v0, 0x00CB0000u); // footprint
                R.f(12, g.read<float>(kPointX));
                R.f(13, g.read<float>(kPointZ));
                R.u64(a0, R(s2));
                PES6_CALL(fnRunTo, 0x912D14u);
                PES6_BACK(0x912D1Cu, 0x912BD4u);
            }
#undef PL
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 64));
            c->f[23] = g.read<float>(sp + 12);
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
            c->f[22] = g.read<float>(sp + 8);
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            c->f[21] = g.read<float>(sp + 4);
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            c->f[20] = g.read<float>(sp + 0);
            R.s32(spr, sp + 80u);
            c->branch_pc = 0x00912D40u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiPositioningRewrites()
    {
        parseTuning();
        Rewrite r{"Pes6Ai_OffBallPoint", "aipos", 0x00912D50u, &offBallPoint, false, 400000, 20000, 64, 0, {}};
        r.image = "training_free";
        r.wholeRam = true;
        add(r);
        Rewrite f{"Pes6Ai_FormationPoint", "aipos", 0x009E20D0u, &formationPoint, false, 400000, 20000, 64, 0, {}};
        f.image = "game";
        f.wholeRam = true;
        add(f);
        Rewrite d{"Pes6Ai_DefensivePoint", "aipos", 0x00912530u, &defensivePoint, false, 400000, 20000, 64, 0, {}};
        d.image = "training_free";
        d.wholeRam = true;
        add(d);
    }
}
