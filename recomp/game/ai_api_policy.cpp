// The alternative policies of the AI API (docs/AI_API.md §5). Deterministic: functions of the observation only.
#include "ai_api_policy.h"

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
        // nobody of the team has presses it; the one with the ball runs at the opponents' goal, shoots inside ~29 m
        // (SQUARE held 10 ticks) and passes forward (CROSS, 3 ticks, the receiver in +0x48) when an opponent is close.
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
                const PlayerObs *pl = &o.player[1 + 11 * team];
                const float g = pl[0].goalDir >= 0 ? 1.0f : -1.0f;
                const float bx = o.ball.pos[0], bz = o.ball.pos[2];
                const float bu = std::fmax(-1.0f, std::fmin(1.0f, bx * g / kGoalX));
                const uint8_t holder = o.match.feetOwner;
                const bool ours = holder >= 1 + 11 * team && holder <= 11 + 11 * team;
                int presser = -1;
                float best = 1e30f;
                for (int i = 1; i < 11; ++i) // (not the keeper)
                {
                    const float dx = pl[i].pos[0] - bx, dz = pl[i].pos[2] - bz, d = dx * dx + dz * dz;
                    if (pl[i].active && d < best)
                        best = d, presser = i;
                }
                // the one with the ball: shoot inside ~20 m of the goal, pass when an opponent is close
                const PlayerObs *opp = &o.player[1 + 11 * (1 - team)];
                for (int i = 0; i < 11; ++i)
                {
                    Kick &k = kick_[team][i];
                    if (holder != pl[i].id)
                    {
                        k = Kick{};
                        continue;
                    }
                    if (k.ticks)
                        continue; // (a kick under way)
                    const float gx = kGoalX * g, dGoal = std::fabs(gx - pl[i].pos[0]);
                    float near = 1e30f;
                    for (int j = 0; j < 11; ++j)
                        if (opp[j].active)
                            near = std::fmin(near, std::hypot(opp[j].pos[0] - pl[i].pos[0], opp[j].pos[2] - pl[i].pos[2]));
                    if (dGoal < kShootRange && std::fabs(pl[i].pos[2]) < 4000.0f)
                        k = Kick{kShoot, 10, 0}, ++shots_;
                    else if (near < 900.0f)
                    {
                        int to = -1;
                        float bestAhead = -1e30f;
                        for (int j = 1; j < 11; ++j)
                        {
                            if (j == i || !pl[j].active)
                                continue;
                            const float ahead = (pl[j].pos[0] - pl[i].pos[0]) * g;
                            const float d = std::hypot(pl[j].pos[0] - pl[i].pos[0], pl[j].pos[2] - pl[i].pos[2]);
                            if (d > 1000.0f && d < 6000.0f && ahead > bestAhead)
                                bestAhead = ahead, to = j;
                        }
                        if (to >= 0)
                            k = Kick{kPass, 3, pl[to].id}, ++passes_;
                    }
                }
                for (int i = 0; i < 11; ++i)
                {
                    if (!(due & (1u << i)))
                        continue;
                    float u = kSlots[i][0] + (i ? 0.45f * bu : 0.0f), v = kSlots[i][1];
                    u = std::fmax(-0.95f, std::fmin(0.9f, u));
                    float x = u * kGoalX * g, z = v * kHalfWidth;
                    if (holder == pl[i].id)
                        x = kGoalX * g, z = 0.0f; // run at the goal
                    else if (!ours && i == presser)
                        x = bx, z = bz; // press the ball
                    out[i].aimX = out[i].homeX = x;
                    out[i].aimZ = out[i].homeZ = z;
                    out[i].buttons = 0;
                    out[i].pressed = 0;
                    Kick &k = kick_[team][i];
                    if (k.ticks)
                    {
                        out[i].buttons = k.button;
                        out[i].pressed = k.first ? 0u : k.button;
                        k.first = true;
                        if (k.to)
                        {
                            const PlayerObs &r = o.player[k.to];
                            out[i].target = k.to;
                            out[i].aimX = out[i].homeX = r.pos[0];
                            out[i].aimZ = out[i].homeZ = r.pos[2];
                        }
                        --k.ticks;
                        ++kicks;
                    }
                }
            }
            void report(char *buf, size_t n) const override
            {
                std::snprintf(buf, n, "shots %llu, passes %llu (kick ticks %llu)", (unsigned long long)shots_,
                              (unsigned long long)passes_, (unsigned long long)kicks);
            }
            uint64_t kicks = 0;

        private:
            uint64_t shots_ = 0, passes_ = 0;
            static constexpr uint32_t kShoot = 0x8000u, kPass = 0x4000u; // the commands' bits as the game's AI gives them (+0xB4)
            static constexpr float kShootRange = 7500.0f;
            struct Kick
            {
                uint32_t button = 0;
                int ticks = 0;
                uint8_t to = 0;
                bool first = false;
            };
            Kick kick_[2][11] = {};
        };
    }

    std::unique_ptr<Policy> makePolicy(const char *name)
    {
        if (std::strcmp(name, "simple") == 0)
            return std::make_unique<SimplePolicy>();
        return nullptr;
    }
}
