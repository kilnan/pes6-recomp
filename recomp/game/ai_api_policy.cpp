// The alternative policies of the AI API (docs/AI_API.md §5). Deterministic: functions of the observation only.
#include "ai_api_policy.h"
#include "ai_api_keeper_verbs.h"
#include "ai_api_policy_basic.h"
#include "ai_api_restart_verbs.h"
#include "ai_api_verbs.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace pes6::aiapi
{
    namespace
    {
        constexpr float kGoalX = 13465.0f; // the goal line (GAME_BALL.md)
        constexpr float kHalfWidth = 8000.0f;

        // "simple": every one of the 11 holds a slot of a 4-4-2 shifted with the ball; the team-mate nearest a ball
        // nobody of the team has presses it. The one with the ball acts only through the on-ball verbs
        // (ai_api_verbs.h): shoot inside ~29 m, pass to a free team-mate ahead when pressed (or now and then), otherwise
        // dribble into space (away from the nearest opponent, towards the goal), sprinting when nobody is close.
        class SimplePolicy : public Policy
        {
        public:
            const char *name() const override { return "simple"; }
            void decide(const Observation &o, int team, uint32_t due, Intent out[11]) override
            {
                // formation in attack coordinates: u from -1 (own goal) to +1, v across
                static const float kSlots[11][2] = {{-0.92f, 0.0f},  {-0.62f, -0.6f}, {-0.66f, -0.2f}, {-0.66f, 0.2f},
                                                    {-0.62f, 0.6f},  {-0.22f, -0.6f}, {-0.26f, -0.2f}, {-0.26f, 0.2f},
                                                    {-0.22f, 0.6f},  {0.18f, -0.15f}, {0.18f, 0.15f}};
                // the two teams by squad slot (o.member: player[0] is nobody, never active)
                PlayerObs pl[11], opp[11];
                for (int i = 0; i < 11; ++i)
                    pl[i] = o.player[o.member[team][i]], opp[i] = o.player[o.member[1 - team][i]];
                const float g = pl[0].goalDir >= 0 ? 1.0f : -1.0f;
                const float bx = o.ball.pos[0], bz = o.ball.pos[2];
                const float bu = std::fmax(-1.0f, std::fmin(1.0f, bx * g / kGoalX));
                const uint8_t holder = o.match.feetOwner;
                const bool ours = holder >= 1 && holder <= 22 && (o.player[holder].team & 1) == team;
                int presser = -1;
                float best = 1e30f;
                for (int i = 1; i < 11; ++i) // (not the keeper)
                {
                    const float dx = pl[i].pos[0] - bx, dz = pl[i].pos[2] - bz, d = dx * dx + dz * dz;
                    if (pl[i].active && d < best)
                        best = d, presser = i;
                }
                auto nearestOpp = [&](float x, float z, int *who = nullptr) {
                    float n = 1e30f;
                    for (int j = 0; j < 11; ++j)
                        if (opp[j].active)
                        {
                            const float d = std::hypot(opp[j].pos[0] - x, opp[j].pos[2] - z);
                            if (d < n)
                                n = d, who ? *who = j : 0;
                        }
                    return n;
                };
                ++tick_[team];
                if (o.match.setPiece == 0)
                    throwWait_[team] = 0;
                for (int i = 0; i < 11; ++i)
                {
                    if (!(due & (1u << i)))
                        continue;
                    float u = kSlots[i][0] + (i ? 0.45f * bu : 0.0f), v = kSlots[i][1];
                    u = std::fmax(-0.95f, std::fmin(0.9f, u));
                    float x = u * kGoalX * g, z = v * kHalfWidth;
                    if (!ours && i == presser)
                        x = bx, z = bz; // press the ball
                    out[i].aimX = out[i].homeX = x;
                    out[i].aimZ = out[i].homeZ = z;
                    out[i].buttons = 0;
                    out[i].pressed = 0;
                    if (!pl[i].active || holder != pl[i].id)
                    {
                        cool_[team][i] = 0;
                        continue;
                    }
                    // ---- the player on the ball: verbs only
                    const PlayerObs &me = pl[i];
                    const float mx = me.pos[0], mz = me.pos[2], gx = kGoalX * g;
                    int nearWho = -1;
                    const float near = nearestOpp(mx, mz, &nearWho);
                    verbs::OnBall act;
                    if (o.match.setPiece != 0)
                    {
                        // a restart with the ball at our player's feet (kick-off, free kick, corner): wait for the others
                        // to take their places, then pass to the best free team-mate (shoot a free kick in range)
                        if (++restartWait_[team] < kRestartWait || cool_[team][i] > 0)
                        {
                            cool_[team][i] -= cool_[team][i] > 0;
                            act = verbs::hold();
                        }
                        else if (std::fabs(gx - mx) < kShootRange * 0.8f && std::fabs(mz) < 3000.0f)
                            act = verbs::shoot(verbs::dirToward(gx - mx, -mz * 0.5f)), cool_[team][i] = 40, ++restartKicks_[team];
                        else
                        {
                            const int to = bestReceiver(pl, i, mx, mz, g, nearestOpp, true);
                            if (to >= 0)
                            {
                                act = verbs::pass(pl[to].id, verbs::dirToward(pl[to].pos[0] - mx, pl[to].pos[2] - mz));
                                act.decision = act.substep = -1; // (keep the restart's own decision)
                                cool_[team][i] = 40, ++restartKicks_[team];
                            }
                            else
                                act = verbs::hold();
                        }
                        verbs::encode(act, out[i]);
                        continue;
                    }
                    restartWait_[team] = 0;
                    if (cool_[team][i] > 0)
                    {
                        --cool_[team][i]; // a kick was ordered: the execution layer is on it, keep the stick still
                        act = verbs::dribble(verbs::Dir::None);
                    }
                    else if (std::fabs(gx - mx) < kShootRange && std::fabs(mz) < 4000.0f)
                    {
                        act = verbs::shoot(verbs::dirToward(gx - mx, -mz * 0.5f)), ++shots_[team];
                        cool_[team][i] = 40;
                    }
                    else
                    {
                        int to = -1;
                        float bestScore = -1e30f;
                        for (int j = 1; j < 11; ++j)
                        {
                            if (j == i || !pl[j].active)
                                continue;
                            const float dx = pl[j].pos[0] - mx, dz = pl[j].pos[2] - mz, d = std::hypot(dx, dz);
                            const float free = nearestOpp(pl[j].pos[0], pl[j].pos[2]);
                            if (d < 1200.0f || d > 7000.0f || free < 700.0f)
                                continue;
                            const float score = dx * g + 0.5f * free;
                            if (score > bestScore)
                                bestScore = score, to = j;
                        }
                        const bool pressed = near < 900.0f;
                        const bool aheadFree = to >= 0 && (pl[to].pos[0] - mx) * g > 800.0f;
                        if (to >= 0 && (pressed || (aheadFree && tick_[team] % 50u == 0u)))
                        {
                            const PlayerObs &r = pl[to];
                            act = verbs::pass(r.id, verbs::dirToward(r.pos[0] - mx, r.pos[2] - mz));
                            ++passes_[team];
                            cool_[team][i] = 40;
                        }
                        else
                        {
                            // dribble: towards the goal, bent away from the nearest opponent when one is close
                            float dx = gx - mx, dz = -mz * 0.3f;
                            const float l = std::hypot(dx, dz);
                            dx /= l, dz /= l;
                            if (nearWho >= 0 && near < 1500.0f)
                            {
                                const float ox = mx - opp[nearWho].pos[0], oz = mz - opp[nearWho].pos[2], ol = std::hypot(ox, oz);
                                const float w = (1500.0f - near) / 1500.0f;
                                dx += 1.5f * w * ox / ol, dz += 1.5f * w * oz / ol;
                            }
                            if (std::fabs(mz) > 7000.0f && dz * mz > 0.0f)
                                dz = 0.0f; // (stay on the pitch)
                            act = verbs::dribble(verbs::dirToward(dx, dz), near > 1500.0f);
                            ++dribbles_[team];
                        }
                    }
                    verbs::encode(act, out[i]);
                }
            }
            // the best free team-mate to pass to (forward preferred); any = also backwards and close ones (restarts)
            template <class N>
            static int bestReceiver(const PlayerObs *pl, int i, float mx, float mz, float g, N &&nearestOpp, bool any)
            {
                int to = -1;
                float bestScore = -1e30f;
                for (int j = 1; j < 11; ++j)
                {
                    if (j == i || !pl[j].active)
                        continue;
                    const float dx = pl[j].pos[0] - mx, dz = pl[j].pos[2] - mz, d = std::hypot(dx, dz);
                    const float free = nearestOpp(pl[j].pos[0], pl[j].pos[2]);
                    if (d > 7000.0f || (!any && (d < 1200.0f || free < 700.0f)))
                        continue;
                    const float score = dx * g * (any ? 0.3f : 1.0f) + 0.5f * free - (any ? 0.3f * d : 0.0f);
                    if (score > bestScore)
                        bestScore = score, to = j;
                }
                return to;
            }
            // pitch direction -> the game's angle (0x10000 = full turn; measured on a throw-in: 0xC000 = +z)
            static uint16_t angleOf(float dx, float dz) { return uint16_t(int32_t(std::atan2(-dz, dx) * (32768.0f / 3.14159265f)) & 0xFFFF); }

            // a restart taker's decision outside 0x96F290 (docs/AI_API.md §10.4): only the restart verbs
            void decideRestart(const Observation &o, int team, uint8_t slot, RestartAsk ask, RestartIntent &out) override
            {
                if (slot >= 11)
                    return;
                PlayerObs pl[11], opp[11];
                for (int i = 0; i < 11; ++i)
                    pl[i] = o.player[o.member[team][i]], opp[i] = o.player[o.member[1 - team][i]];
                const float g = pl[0].goalDir >= 0 ? 1.0f : -1.0f;
                const float mx = pl[slot].pos[0], mz = pl[slot].pos[2];
                auto nearestOpp = [&](float x, float z) {
                    float n = 1e30f;
                    for (int j = 0; j < 11; ++j)
                        if (opp[j].active)
                            n = std::fmin(n, std::hypot(opp[j].pos[0] - x, opp[j].pos[2] - z));
                    return n;
                };
                const int to = bestReceiver(pl, slot, mx, mz, g, nearestOpp, true);
                rverbs::RestartVerb v;
                switch (ask)
                {
                case RestartAsk::ThrowIn:
                    if (to >= 0)
                    {
                        const bool now = ++throwWait_[team] >= kRestartWait;
                        v = rverbs::throwIn(pl[to].id, verbs::dirToward(pl[to].pos[0] - mx, pl[to].pos[2] - mz), now, angleOf(pl[to].pos[0] - mx, pl[to].pos[2] - mz));
                        restartKicks_[team] += throwWait_[team] == kRestartWait; // (the command is held until the throw, as the game does)
                    }
                    break;
                case RestartAsk::GoalKick:
                case RestartAsk::PlacedAim:
                {
                    const float tx = to >= 0 ? pl[to].pos[0] : mx + g * 3000.0f, tz = to >= 0 ? pl[to].pos[2] : mz;
                    v = ask == RestartAsk::GoalKick ? rverbs::goalKick(to >= 0 ? pl[to].id : 0, angleOf(tx - mx, tz - mz))
                                                    : rverbs::placedAim(to >= 0 ? pl[to].id : 0, angleOf(tx - mx, tz - mz));
                    break;
                }
                default: break; // first-time kicks and the set-piece memory: nothing
                }
                ++restartAnswers_[team];
                rverbs::encode(v, out);
            }

            // the keeper (docs/AI_API.md §9.4, §13): only the keeper verbs. Positioning: on the line between the ball and
            // the middle of its goal, ~1.6 m off the goal line and at most ~2.4 m across; on a shot (the ball heading
            // between the posts) it goes to the predicted crossing point, gets set (stance act) and starts the save
            // (class 150, the execution works out dive/catch/parry) when the ball is close; it comes out to a loose
            // ball in its area it is nearer to than any opponent, and towards a lone attacker on the ball in the area
            void decideKeeper(const Observation &o, int team, KeeperAsk ask, KeeperIntent &out) override
            {
                const PlayerObs &k = o.player[o.member[team][0]];
                const float g = k.goalDir >= 0 ? 1.0f : -1.0f; // the goal it attacks is at +g: its own at -g
                const float ownX = -g * kGoalX;
                const float bx = o.ball.pos[0], bz = o.ball.pos[2], by = o.ball.pos[1];
                // the ball's flight towards our goal line (per vblank: speed / 216; y down positive, gravity +225/216)
                const float a = float(o.ball.dir) * (6.2831853f / 65536.0f), v = float(o.ball.speed) / 216.0f;
                const float vx = std::cos(a) * v, vz = -std::sin(a) * v, vy = o.ball.vy / 216.0f;
                float t = -1.0f, cz = 0.0f, cy = 0.0f;
                if (vx * -g > 2.0f)
                {
                    t = (ownX - bx) / vx;
                    cz = bz + vz * t, cy = by + vy * t + 0.5f * (225.0f / 216.0f) * t * t;
                }
                const uint8_t holder = o.match.feetOwner;
                const bool free = holder < 1 || holder > 22;
                const bool shot = free && o.match.setPiece == 0 && t > 0.0f && t < 45.0f && std::fabs(cz) < 1150.0f && cy > -700.0f && v > 7.0f;
                // the keeper's distance to the ball vs the nearest opponent's
                const float kd = std::hypot(k.pos[0] - bx, k.pos[2] - bz);
                float od = 1e30f, dd = 1e30f; // nearest opponent, nearest team-mate (not the keeper)
                for (int j = 0; j < 11; ++j)
                {
                    const PlayerObs &q = o.player[o.member[1 - team][j]];
                    if (q.active)
                        od = std::fmin(od, std::hypot(q.pos[0] - bx, q.pos[2] - bz));
                    const PlayerObs &m = o.player[o.member[team][j]];
                    if (j && m.active)
                        dd = std::fmin(dd, std::hypot(m.pos[0] - bx, m.pos[2] - bz));
                }
                const bool inBox = (bx - ownX) * g < 4200.0f && std::fabs(bz) < 5150.0f;
                const bool theirs = !free && (o.player[holder].team & 1) != team;
                const bool loose = free && inBox && o.match.setPiece == 0 && by > -150.0f && kd + 200.0f < od && kd < dd + 400.0f;
                const bool oneOnOne = theirs && inBox && o.match.setPiece == 0 && dd > 600.0f;
                const uint64_t tk = o.tick;
                kverbs::KeeperVerb vb;
                switch (ask)
                {
                case KeeperAsk::Stance: vb = kverbs::stance(shot && t < 30.0f); break;
                case KeeperAsk::React: vb = kverbs::react(kTrackCase); break;
                case KeeperAsk::Point:
                {
                    const float dx = bx - ownX, dz = bz;
                    float px = ownX + g * 400.0f, pz = 0.0f;
                    if (std::hypot(dx, dz) > 1.0f)
                        pz = std::fmax(-600.0f, std::fmin(600.0f, dz / std::fabs(dx > 1.0f ? dx : 1.0f) * 400.0f + 0.15f * bz));
                    if (shot)
                        pz = std::fmax(-900.0f, std::fmin(900.0f, cz)), px = ownX + g * 200.0f, ++kShotTicks_[team];
                    else if (loose)
                        px = bx, pz = bz, ++kOutTicks_[team]; // come out and take it
                    else if (oneOnOne)
                    {
                        // narrow the angle: out along the line to the ball, at most ~5 m
                        const float l = std::hypot(dx, dz), go = std::fmin(1300.0f, 0.45f * l);
                        px = ownX + dx / l * go, pz = dz / l * go, ++kOutTicks_[team];
                    }
                    vb = kverbs::position(px, pz);
                    ++keeperPoints_[team];
                    break;
                }
                case KeeperAsk::Action:
                case KeeperAsk::Hands:
                case KeeperAsk::Dive:
                case KeeperAsk::Claim:
                case KeeperAsk::Save:
                    // the save when the ball is about to arrive (once per shot: the class runs its course)
                    if (shot && t < 18.0f && out.actionClass != 150 && tk > lastSave_[team] + 30u)
                    {
                        vb = kverbs::save(out, ask);
                        lastSave_[team] = tk, ++kSaves_[team];
                    }
                    else
                        vb = kverbs::noAction(ask);
                    break;
                default: return;
                }
                kverbs::encode(vb, out);
            }
            void report(char *buf, size_t n) const override
            {
                std::snprintf(buf, n,
                              "verbs: shots %llu/%llu, passes %llu/%llu, dribble ticks %llu/%llu, keeper points %llu/%llu, restart kicks/throws %llu/%llu, "
                              "restart answers %llu/%llu, keeper: shot ticks %llu/%llu, saves started %llu/%llu, coming-out ticks %llu/%llu (team 0/1)",
                              (unsigned long long)shots_[0], (unsigned long long)shots_[1], (unsigned long long)passes_[0],
                              (unsigned long long)passes_[1], (unsigned long long)dribbles_[0], (unsigned long long)dribbles_[1],
                              (unsigned long long)keeperPoints_[0], (unsigned long long)keeperPoints_[1], (unsigned long long)restartKicks_[0],
                              (unsigned long long)restartKicks_[1], (unsigned long long)restartAnswers_[0], (unsigned long long)restartAnswers_[1],
                              (unsigned long long)kShotTicks_[0], (unsigned long long)kShotTicks_[1], (unsigned long long)kSaves_[0], (unsigned long long)kSaves_[1],
                              (unsigned long long)kOutTicks_[0], (unsigned long long)kOutTicks_[1]);
            }

        protected:
            static constexpr float kShootRange = 7500.0f;
            static constexpr int kTrackCase = 8; // +0x4A: the case of most of the game's point questions in play (32.312 of 60.813)
            static constexpr int kRestartWait = 60; // ticks a restart taker waits before kicking / throwing
            uint64_t shots_[2] = {}, passes_[2] = {}, dribbles_[2] = {}, tick_[2] = {}, keeperPoints_[2] = {}, restartKicks_[2] = {}, restartAnswers_[2] = {};
            uint64_t kShotTicks_[2] = {}, kSaves_[2] = {}, kOutTicks_[2] = {}, lastSave_[2] = {};
            int restartWait_[2] = {}, throwWait_[2] = {};
            int cool_[2][11] = {};
        };
    }

    namespace
    {
        // "basic" (docs/AI_API.md §14, ai_api_policy_basic.h): shape, pressing, marking, support and the on-ball choices;
        // the keeper and the restart takers' questions as in "simple"
        class BasicPolicy final : public SimplePolicy
        {
        public:
            const char *name() const override { return "basic"; }
            void decide(const Observation &o, int team, uint32_t due, Intent out[11]) override
            {
                (void)due; // (decides all 11; the host applies each one's Intent when the game asks for it)
                basic::decide(o, team & 1, t_[team & 1], out);
            }
            void report(char *buf, size_t n) const override
            {
                char k[256];
                SimplePolicy::report(k, sizeof(k));
                const basic::Team &a = t_[0], &b = t_[1];
                std::snprintf(buf, n,
                              "basic (team 0/1): shots %llu/%llu, passes %llu/%llu (through %llu/%llu, lofted %llu/%llu), clears %llu/%llu, "
                              "dribble ticks %llu/%llu, press ticks %llu/%llu, challenges %llu/%llu, mark ticks %llu/%llu, restart kicks %llu/%llu; keeper and restarts: %s",
                              (unsigned long long)a.shots, (unsigned long long)b.shots, (unsigned long long)a.passes, (unsigned long long)b.passes,
                              (unsigned long long)a.through, (unsigned long long)b.through, (unsigned long long)a.lofted, (unsigned long long)b.lofted,
                              (unsigned long long)a.clears, (unsigned long long)b.clears, (unsigned long long)a.dribbles, (unsigned long long)b.dribbles,
                              (unsigned long long)a.presses, (unsigned long long)b.presses, (unsigned long long)a.challenges, (unsigned long long)b.challenges, (unsigned long long)a.marks, (unsigned long long)b.marks,
                              (unsigned long long)a.restartKicks, (unsigned long long)b.restartKicks, k);
            }

        private:
            basic::Team t_[2];
        };
    }

    std::unique_ptr<Policy> makePolicy(const char *name)
    {
        if (std::strcmp(name, "basic") == 0)
            return std::make_unique<BasicPolicy>();
        if (std::strcmp(name, "simple") == 0)
            return std::make_unique<SimplePolicy>();
        return nullptr;
    }
}
