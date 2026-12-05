// The alternative policies of the AI API (docs/AI_API.md §5). Deterministic: functions of the observation only.
#include "ai_api_policy.h"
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
        class SimplePolicy final : public Policy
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
            void report(char *buf, size_t n) const override
            {
                std::snprintf(buf, n, "verbs: shots %llu/%llu, passes %llu/%llu, dribble ticks %llu/%llu (team 0/1)", (unsigned long long)shots_[0],
                              (unsigned long long)shots_[1], (unsigned long long)passes_[0], (unsigned long long)passes_[1],
                              (unsigned long long)dribbles_[0], (unsigned long long)dribbles_[1]);
            }

        private:
            static constexpr float kShootRange = 7500.0f;
            uint64_t shots_[2] = {}, passes_[2] = {}, dribbles_[2] = {}, tick_[2] = {};
            int cool_[2][11] = {};
        };
    }

    std::unique_ptr<Policy> makePolicy(const char *name)
    {
        if (std::strcmp(name, "simple") == 0)
            return std::make_unique<SimplePolicy>();
        return nullptr;
    }
}
