// The "basic" policy of the AI API (docs/AI_API.md §14): a team that looks like football and can be played against.
// Deterministic (a function of the observations and its own counters). Only the API: the Intent's run-to point for the
// players off the ball, the on-ball verbs (ai_api_verbs.h) for the one on the ball, the keeper and restart verbs.
//
//   shape      a 4-4-2 in attack coordinates; the block shifts with the ball (up/down and towards its side), compact
//              without the ball (narrow, lines close), wide and high with it; one back line (the four defenders on the
//              same depth, never deeper than needed, never past the ball)
//   pressing   the nearest one goes to the ball; the second nearest covers goal-side of it
//   marking    without the ball the others stand goal-side of the nearest unmarked opponent in their zone, on the line
//              ball -> opponent (the passing lane), one marker per opponent
//   support    with the ball the two nearest offer an angle; the forwards stay onside on the second-last defender
//   on ball    shoot with a sight of goal, clear under pressure in the own box, pass to the best open team-mate (free
//              lane, progress, space; through ball into the forwards' run, lofted when long), else dribble into space
#pragma once
#include "ai_api.h"
#include "ai_api_verbs.h"

#include <cmath>

namespace pes6::aiapi::basic
{
    constexpr float kGoalX = 13465.0f;   // the goal line
    constexpr float kTouchZ = 8600.0f;   // the touch line [I: 68 m at ~255 units per metre]
    constexpr float kBoxX = 13465.0f - 4200.0f, kBoxZ = 5150.0f; // the penalty area
    constexpr float kPostZ = 930.0f;     // a post [I: 7.32 m]

    struct P2
    {
        float x = 0, z = 0;
    };
    inline float dist(P2 a, P2 b) { return std::hypot(a.x - b.x, a.z - b.z); }
    // distance of c from the segment a-b and where along it (0..1)
    inline float segDist(P2 a, P2 b, P2 c, float *t = nullptr)
    {
        const float dx = b.x - a.x, dz = b.z - a.z, l2 = dx * dx + dz * dz;
        float u = l2 > 1.0f ? ((c.x - a.x) * dx + (c.z - a.z) * dz) / l2 : 0.0f;
        u = std::fmax(0.0f, std::fmin(1.0f, u));
        if (t)
            *t = u;
        return std::hypot(a.x + u * dx - c.x, a.z + u * dz - c.z);
    }
    inline float clampf(float v, float lo, float hi) { return std::fmax(lo, std::fmin(hi, v)); }

    struct Team
    {
        // squad slot -> base place (attack coordinates: u = along the pitch, -1 own goal .. +1 the goal attacked; v
        // across, -1..+1). 4-4-2: 0 keeper, 1-4 the back four (left to right), 5-8 midfield, 9-10 forwards
        static constexpr float kBase[11][2] = {{-0.95f, 0.0f}, {-0.70f, -0.62f}, {-0.74f, -0.22f}, {-0.74f, 0.22f}, {-0.70f, 0.62f},
                                               {-0.38f, -0.62f}, {-0.42f, -0.20f}, {-0.42f, 0.20f}, {-0.38f, 0.62f},
                                               {-0.08f, -0.18f}, {-0.08f, 0.18f}};
        static bool defender(int i) { return i >= 1 && i <= 4; }
        static bool forward(int i) { return i >= 9; }

        // per-team memory (counters only)
        int cool[11] = {};       // ticks a kick order is left to the execution
        int carry = 0;           // ticks the current holder has had the ball
        uint8_t lastHolder = 0;
        int restartWait = 0;
        int challengeCool = 0;
        uint64_t challenges = 0;
        uint64_t shots = 0, passes = 0, through = 0, lofted = 0, clears = 0, dribbles = 0, presses = 0, marks = 0, restartKicks = 0;
    };

    // the whole team for one tick (out[i] comes in with the player's record; only aim/home/buttons/pressed and the
    // on-ball verb's fields are written)
    inline void decide(const Observation &o, int team, Team &T, Intent out[11])
    {
        PlayerObs pl[11], op[11];
        for (int i = 0; i < 11; ++i)
            pl[i] = o.player[o.member[team][i]], op[i] = o.player[o.member[1 - team][i]];
        const float g = pl[0].goalDir >= 0 ? 1.0f : -1.0f; // the goal attacked is at x = +g * kGoalX
        auto U = [&](float x) { return x * g / kGoalX; };   // pitch x -> attack u
        auto X = [&](float u) { return u * g * kGoalX; };
        const P2 ball{o.ball.pos[0], o.ball.pos[2]};
        const float bu = clampf(U(ball.x), -1.0f, 1.0f), bv = clampf(ball.z / kTouchZ, -1.0f, 1.0f);
        const uint8_t holder = o.match.feetOwner;
        const bool held = holder >= 1 && holder <= 22;
        const bool ours = held && (o.player[holder].team & 1) == team;
        const bool theirs = held && !ours;
        // without a holder the ball counts as ours if our last touch and it is not near an opponent (a pass on its way)
        bool attacking = ours;
        if (!held && o.match.lastTouch >= 1 && o.match.lastTouch <= 22)
            attacking = (o.player[o.match.lastTouch].team & 1) == team;
        if (T.challengeCool > 0)
            --T.challengeCool;
        if (holder != T.lastHolder)
            T.carry = 0, T.lastHolder = holder;
        else
            ++T.carry;

        auto pos = [](const PlayerObs &p) { return P2{p.pos[0], p.pos[2]}; };
        auto nearestOpp = [&](P2 c, int *who = nullptr) {
            float n = 1e30f;
            for (int j = 0; j < 11; ++j)
                if (op[j].active)
                {
                    const float d = dist(pos(op[j]), c);
                    if (d < n)
                    {
                        n = d;
                        if (who)
                            *who = j;
                    }
                }
            return n;
        };
        // the offside line: the second-last opponent (the keeper included) or the ball if further
        float offU = -1.0f;
        {
            float a = -2.0f, b = -2.0f; // the two largest u of the opponents
            for (int j = 0; j < 11; ++j)
                if (op[j].active)
                {
                    const float u = U(op[j].pos[0]);
                    if (u > a)
                        b = a, a = u;
                    else if (u > b)
                        b = u;
                }
            offU = std::fmax(std::fmax(b, bu), 0.0f);
        }

        // ---- the place of each one off the ball
        P2 place[11];
        const float depth = attacking ? 0.55f : 0.42f;  // how much the block follows the ball up/down
        const float width = attacking ? 1.0f : 0.68f;   // compact without the ball
        const float lean = attacking ? 0.20f : 0.38f;   // shift towards the ball's side
        float lineU = -0.80f;                           // the back line
        for (int i = 0; i < 11; ++i)
        {
            float u = Team::kBase[i][0] + depth * (bu + 0.15f) + (attacking ? 0.12f : 0.0f);
            float v = Team::kBase[i][1] * width + lean * bv;
            if (Team::defender(i))
                u = std::fmax(u, -0.84f);
            if (Team::forward(i))
                u = std::fmin(u, offU - 0.015f);
            place[i] = P2{X(clampf(u, -0.93f, 0.92f)), clampf(v, -0.95f, 0.95f) * kTouchZ};
        }
        {
            // one back line: the deepest of the four (never behind the ball by more than ~12 m, never past it)
            float m = 1.0f;
            for (int i = 1; i <= 4; ++i)
                m = std::fmin(m, U(place[i].x));
            m = std::fmin(m, bu - 0.03f);
            lineU = std::fmax(m, -0.86f);
            for (int i = 1; i <= 4; ++i)
                place[i].x = X(lineU);
        }
        (void)lineU;

        // ---- pressing and covering (without the ball, or a loose ball nearer to them)
        int presser = -1, cover = -1;
        if (!ours)
        {
            float b1 = 1e30f, b2 = 1e30f;
            for (int i = 1; i < 11; ++i)
            {
                if (!pl[i].active)
                    continue;
                const float d = dist(pos(pl[i]), ball);
                if (d < b1)
                    b2 = b1, cover = presser, b1 = d, presser = i;
                else if (d < b2)
                    b2 = d, cover = i;
            }
            if (presser >= 0)
            {
                // go at the ball, a bit goal-side when it is held (cut the way to goal)
                const float gx = -g * kGoalX;
                P2 to = ball;
                if (theirs)
                {
                    const float dx = gx - ball.x, dz = -ball.z, l = std::hypot(dx, dz);
                    to.x += dx / l * 120.0f, to.z += dz / l * 120.0f;
                }
                place[presser] = to;
                ++T.presses;
                // the challenge: next to the holder, start class 67 (action 0) as the game's AI does off the ball
                // [F: catalogue ks_proof1, class 7 -> 67 with only class and action written; the ball won within 90 ticks
                // in 3 of the 4 starts within 1.2 m of the ball]
                if (theirs && dist(pos(pl[presser]), ball) < 650.0f && pl[presser].actionClass == 7 && T.challengeCool <= 0)
                {
                    out[presser].actionClass = 67, out[presser].action = 0;
                    T.challengeCool = 45, ++T.challenges;
                }
            }
            if (cover >= 0 && theirs && bu < 0.35f)
            {
                // the second one: goal-side of the ball, ~7 m
                const float gx = -g * kGoalX, dx = gx - ball.x, dz = -ball.z * 0.6f, l = std::hypot(dx, dz);
                place[cover] = P2{ball.x + dx / l * 1800.0f, ball.z + dz / l * 1800.0f};
            }
        }

        // ---- marking (without the ball): goal-side of the nearest free opponent in the zone, on the passing lane
        if (!attacking)
        {
            bool taken[11] = {};
            for (int i = 1; i < 11; ++i)
            {
                if (i == presser || i == cover || !pl[i].active)
                    continue;
                int best = -1;
                float bd = Team::forward(i) ? 1800.0f : 2600.0f; // the zone
                for (int j = 1; j < 11; ++j)
                {
                    if (taken[j] || !op[j].active || op[j].id == holder)
                        continue;
                    const float d = dist(pos(op[j]), place[i]);
                    if (d < bd)
                        bd = d, best = j;
                }
                if (best < 0)
                    continue;
                taken[best] = true;
                const P2 m = pos(op[best]);
                // between the opponent and the ball (the lane), and goal-side
                const float lx = ball.x - m.x, lz = ball.z - m.z, ll = std::fmax(1.0f, std::hypot(lx, lz));
                const float gx = -g * kGoalX - m.x, gz = -m.z, gl = std::fmax(1.0f, std::hypot(gx, gz));
                P2 to{m.x + (lx / ll) * 220.0f + (gx / gl) * 260.0f, m.z + (lz / ll) * 220.0f + (gz / gl) * 260.0f};
                if (Team::defender(i))
                    to.x = g > 0 ? std::fmin(to.x, X(lineU) + 900.0f * g) : std::fmax(to.x, X(lineU) + 900.0f * g); // (keep near the line)
                place[i] = to;
                ++T.marks;
            }
        }

        // ---- support (with the ball): the two nearest team-mates offer an angle at ~12 m
        if (ours)
        {
            int hs = -1;
            for (int i = 0; i < 11; ++i)
                if (pl[i].id == holder)
                    hs = i;
            if (hs >= 0)
            {
                const P2 h = pos(pl[hs]);
                int a = -1, b = -1;
                float da = 1e30f, db = 1e30f;
                for (int i = 1; i < 11; ++i)
                {
                    if (i == hs || !pl[i].active)
                        continue;
                    const float d = dist(place[i], h);
                    if (d < da)
                        db = da, b = a, da = d, a = i;
                    else if (d < db)
                        db = d, b = i;
                }
                const int sup[2] = {a, b};
                for (int k = 0; k < 2; ++k)
                {
                    const int i = sup[k];
                    if (i < 0)
                        continue;
                    // ahead and to the side of the holder, towards the player's own place, in space
                    const float side = place[i].z >= h.z ? 1.0f : -1.0f;
                    P2 to{h.x + g * 1600.0f, h.z + side * 2400.0f};
                    if (Team::forward(i))
                        to.x = X(std::fmin(U(h.x) + 0.25f, offU - 0.015f));
                    to.z = clampf(to.z, -kTouchZ * 0.95f, kTouchZ * 0.95f);
                    // step away from the nearest opponent (a free lane)
                    int w = -1;
                    const float n = nearestOpp(to, &w);
                    if (w >= 0 && n < 900.0f)
                    {
                        const P2 q = pos(op[w]);
                        const float dx = to.x - q.x, dz = to.z - q.z, l = std::fmax(1.0f, std::hypot(dx, dz));
                        to.x += dx / l * (900.0f - n), to.z += dz / l * (900.0f - n);
                    }
                    place[i] = to;
                }
            }
        }

        // ---- write the off-ball intents; then the one on the ball
        for (int i = 0; i < 11; ++i)
        {
            if (i == 0)
                continue; // the keeper: its own questions (decideKeeper)
            out[i].aimX = out[i].homeX = place[i].x;
            out[i].aimZ = out[i].homeZ = place[i].z;
            out[i].buttons = 0;
            out[i].pressed = 0;
            if (!pl[i].active || pl[i].id != holder)
            {
                T.cool[i] = 0;
                continue;
            }
            const PlayerObs &me = pl[i];
            const P2 m = pos(me);
            const float mu = U(m.x);
            const P2 goal{X(1.0f), 0.0f};
            int nw = -1;
            const float near = nearestOpp(m, &nw);
            verbs::OnBall act;
            if (T.cool[i] > 0)
            {
                --T.cool[i];
                verbs::encode(verbs::dribble(verbs::Dir::None), out[i]);
                continue;
            }
            // a team-mate to pass to: lane free of opponents, progress, space at the receiver
            auto bestPass = [&](bool anyDir, float *scoreOut, verbs::Kick *kind) {
                int to = -1;
                float best = -1e30f;
                for (int j = 0; j < 11; ++j)
                {
                    if (j == i || !pl[j].active)
                        continue;
                    P2 r = pos(pl[j]);
                    const float d = dist(r, m);
                    if (d < 700.0f || d > 9000.0f)
                        continue;
                    if (j == 0 && mu > -0.3f)
                        continue; // (back to the keeper only from deep)
                    // a through ball: a forward running beyond, into the space ahead of him
                    bool thr = false;
                    if (Team::forward(j) && U(r.x) > mu + 0.05f && U(r.x) < offU + 0.02f)
                    {
                        const P2 ahead{r.x + g * 900.0f, r.z};
                        if (nearestOpp(ahead) > 1100.0f)
                            r = ahead, thr = true;
                    }
                    float lane = 1e30f;
                    for (int k = 0; k < 11; ++k)
                        if (op[k].active)
                        {
                            float t = 0;
                            const float s = segDist(m, r, pos(op[k]), &t);
                            if (t > 0.05f)
                                lane = std::fmin(lane, s);
                        }
                    const float need = 260.0f + 0.07f * d;
                    if (lane < need)
                        continue;
                    const float space = std::fmin(nearestOpp(r), 2500.0f);
                    if (space < 450.0f)
                        continue;
                    const float prog = (U(r.x) - mu) * kGoalX;
                    if (!anyDir && prog < -1500.0f)
                        continue;
                    float s = prog * 0.9f + space * 0.6f + std::fmin(lane, 1500.0f) * 0.3f - d * 0.12f;
                    if (U(r.x) > 0.55f)
                        s += 800.0f; // the final third
                    if (s > best)
                        best = s, to = j, *kind = thr ? verbs::Kick::Through : d > 4200.0f ? verbs::Kick::Lofted : verbs::Kick::Pass;
                }
                *scoreOut = best;
                return to;
            };
            // the sight of goal: distance, angle, opponents (not the keeper) on the line to the goal
            const float dGoal = dist(m, goal);
            float block = 1e30f;
            for (int k = 1; k < 11; ++k)
                if (op[k].active)
                {
                    float t = 0;
                    const float s = segDist(m, goal, pos(op[k]), &t);
                    if (t > 0.02f && t < 0.95f)
                        block = std::fmin(block, s);
                }
            const bool sight = (dGoal < 4300.0f && std::fabs(m.z) < 3000.0f) || (dGoal < 8000.0f && std::fabs(m.z) < 0.7f * std::fabs(goal.x - m.x) + 1300.0f && block > 200.0f);
            const bool ownBox = mu < -(kBoxX / kGoalX) && std::fabs(m.z) < kBoxZ + 500.0f;
            float ps = 0;
            verbs::Kick kind = verbs::Kick::Pass;
            if (o.match.setPiece != 0)
            {
                // a restart at our feet (kick-off, free kick): let the others take their places, then play it
                if (++T.restartWait < 50)
                {
                    act = verbs::hold();
                    verbs::encode(act, out[i]);
                    continue;
                }
                const int to = bestPass(true, &ps, &kind);
                if (sight && dGoal < 6000.0f)
                    act = verbs::shoot(verbs::dirToward(goal.x - m.x, -m.z * 0.4f)), ++T.shots;
                else if (to >= 0)
                {
                    act = verbs::pass(pl[to].id, verbs::dirToward(pl[to].pos[0] - m.x, pl[to].pos[2] - m.z), kind == verbs::Kick::Through ? verbs::Kick::Pass : kind);
                    act.decision = act.substep = -1; // (keep the restart's own decision)
                    ++T.passes;
                }
                else
                    act = verbs::clear(verbs::dirToward(g, 0.0f)), act.decision = act.substep = -1, ++T.clears;
                T.cool[i] = 40, ++T.restartKicks;
                verbs::encode(act, out[i]);
                continue;
            }
            T.restartWait = 0;
            if (sight)
            {
                // aim off the keeper: the far side of the goal from the keeper
                const float kz = op[0].active ? op[0].pos[2] : 0.0f;
                const float aimZ = kz > m.z * 0.3f ? -kPostZ * 0.7f : kPostZ * 0.7f;
                act = verbs::shoot(verbs::dirToward(goal.x - m.x, aimZ - m.z));
                ++T.shots, T.cool[i] = 40;
            }
            else if (ownBox && near < 700.0f)
            {
                // under pressure in the own box: clear it, wide and long
                act = verbs::clear(verbs::dirToward(g, m.z >= 0 ? 0.8f : -0.8f));
                ++T.clears, T.cool[i] = 40;
            }
            else
            {
                const int to = bestPass(near < 900.0f, &ps, &kind);
                // dribble into space: the best of the stick directions with progress
                verbs::Dir bestDir = verbs::dirToward(g, 0.0f);
                float bestD = -1e30f, bestSpace = 0;
                for (int k = 1; k <= 8; ++k)
                {
                    static const float kd[9][2] = {{0, 0}, {0, -1}, {0.7071f, -0.7071f}, {1, 0}, {0.7071f, 0.7071f}, {0, 1}, {-0.7071f, 0.7071f}, {-1, 0}, {-0.7071f, -0.7071f}};
                    const float dx = kd[k][0], dz = kd[k][1];
                    const float prog = dx * g;
                    if (prog < -0.2f)
                        continue;
                    const P2 ahead{m.x + dx * 900.0f, m.z + dz * 900.0f};
                    if (std::fabs(ahead.z) > kTouchZ - 300.0f || std::fabs(ahead.x) > kGoalX - 200.0f)
                        continue;
                    const float space = std::fmin(nearestOpp(ahead), 2000.0f);
                    // towards the goal's middle in the final third
                    const float centre = U(m.x) > 0.5f ? -std::fabs(ahead.z) * 0.15f : 0.0f;
                    const float s = space + prog * (U(m.x) > 0.3f ? 1100.0f : 700.0f) + centre;
                    if (s > bestD)
                        bestD = s, bestDir = verbs::Dir(k), bestSpace = space;
                }
                const bool pressed = near < 800.0f;
                const bool blocked = bestSpace < 700.0f;
                const bool tempo = T.carry > 45 && ps > 600.0f; // (keep the ball moving)
                if (to >= 0 && (pressed || blocked || tempo || ps > 2600.0f))
                {
                    const PlayerObs &r = pl[to];
                    act = verbs::pass(r.id, verbs::dirToward(r.pos[0] - m.x, r.pos[2] - m.z), kind);
                    ++T.passes, T.through += kind == verbs::Kick::Through, T.lofted += kind == verbs::Kick::Lofted;
                    T.cool[i] = 40;
                }
                else if (pressed && mu < -0.45f)
                    act = verbs::clear(verbs::dirToward(g, m.z >= 0 ? 0.6f : -0.6f)), ++T.clears, T.cool[i] = 40;
                else
                    act = verbs::dribble(bestDir, bestSpace > 1500.0f), ++T.dribbles;
            }
            verbs::encode(act, out[i]);
        }
    }
}
