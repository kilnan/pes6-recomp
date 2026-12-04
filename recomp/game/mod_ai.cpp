// Prototype (docs/MOD_AI.md): an alternative AI driving one controller as a "virtual pad". NOT in the normal build:
// linked only into a private build (work/harness-build-modai). Opt-in:
//   PES6_MODAI=<pad>[:<policy>]   pad 0..7 (PES6's controller order; 0 = port 1 slot A); policy "chase" (default):
//                                 run to the ball, with it run to the opponent's goal and shoot (SQUARE) inside ~35 m (PES6_MODAI_SHOOT=<units>, default 9000);
//                                 during restarts press CROSS now and then (the human's kick-off/throw-in waits for it)
//   PES6_MODAI_LOG=<ticks>        a trace line every <ticks> match ticks (default 25)
//   PES6_REWRITE=modai            needed: the hook is registered in the phase-4 rewrite registry (recomp/game/rewrite.h)
//                                 as a group of its own, so that no existing file has to change; it always "declines",
//                                 i.e. the original 0xAD0A20 runs after it, unchanged
// With PES6_LOCK=<pad>:<team>:<slot> (pes6_input.cpp) the pad keeps one player; without it the game's own player
// switching moves the pad's cursor as for a human.
//
// Seam: the pad state the game reads with scePadRead (ps2_stubs::setPadOverrideStateFor, the same entry the pad
// scripts use). Written at the start of the match tick 0xAD0A20, read by the game at its next pad poll: one tick of
// latency, like a human. The world -> stick mapping is measured in the run (calibration: stick right, then stick down,
// the player's displacement), redone when the camera's quarter 0x59274A changes.
#include "mod_ai.h"
#include "rewrite.h"

#include "ps2_stubs.h"
#include "Stubs/Pad.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace pes6::modai
{
    namespace
    {
        template <class T>
        T rd(const uint8_t *ram, uint32_t a)
        {
            T v;
            std::memcpy(&v, ram + (a & 0x01FFFFFFu), sizeof(T));
            return v;
        }
        constexpr uint32_t kPlayers = 0x0058E5B0u, kPlayerSize = 0x240u, kBallPtr = 0x003E7574u;
        constexpr uint32_t kCursors = 0x00592800u;
        constexpr float kGoalX = 13465.0f;
        const float kShootRange = std::getenv("PES6_MODAI_SHOOT") ? float(std::atof(std::getenv("PES6_MODAI_SHOOT"))) : 9000.0f;

        void takeSnapshot(const uint8_t *ram, Snapshot &s)
        {
            s.setPiece = rd<uint8_t>(ram, 0x00591F24u);
            s.feetOwner = rd<uint8_t>(ram, 0x00591E4Cu);
            s.lastTouch = rd<uint8_t>(ram, 0x00591E57u);
            s.cameraQuarter = rd<uint16_t>(ram, 0x0059274Au);
            s.goalsLeft = rd<int16_t>(ram, 0x00CCBD04u);
            s.goalsRight = rd<int16_t>(ram, 0x00CCBD08u);
            s.minutes = rd<int16_t>(ram, 0x00CCBD0Cu);
            s.seconds = rd<int16_t>(ram, 0x00CCBD10u);
            const uint32_t b = rd<uint32_t>(ram, kBallPtr) & 0x01FFFFFFu;
            if (b)
            {
                s.ball.x = rd<float>(ram, b + 0x10u);
                s.ball.y = rd<float>(ram, b + 0x14u);
                s.ball.z = rd<float>(ram, b + 0x18u);
                s.ball.speed = rd<int32_t>(ram, b + 0x50u);
                s.ball.dir = rd<uint16_t>(ram, b + 0x58u);
                s.ball.state = rd<uint8_t>(ram, b + 0x62u);
            }
            for (int id = 1; id <= 22; ++id)
            {
                const uint32_t p = kPlayers + uint32_t(id) * kPlayerSize;
                PlayerSnap &q = s.p[id];
                q.id = uint8_t(id);
                q.team = rd<uint8_t>(ram, p + 0x12u);
                const uint32_t info = rd<uint32_t>(ram, p + 4u) & 0x01FFFFFFu;
                q.active = info && rd<uint32_t>(ram, info + 0x2Cu) != 0u;
                q.controller = rd<uint8_t>(ram, p + 0x47u);
                q.actionClass = rd<uint8_t>(ram, p + 0x16u);
                q.goalDir = rd<int16_t>(ram, p + 0x14u);
                q.x = rd<float>(ram, p + 0xE0u);
                q.y = rd<float>(ram, p + 0xE4u);
                q.z = rd<float>(ram, p + 0xE8u);
                q.speed = rd<int32_t>(ram, p + 0x1Cu);
                q.heading = rd<uint16_t>(ram, p + 0x26u);
                q.moveDir = rd<uint16_t>(ram, p + 0x28u);
            }
        }

        // ---- the trivial policy: chase the ball, carry it to goal, shoot inside ~20 m
        class ChasePolicy final : public Policy
        {
        public:
            const char *name() const override { return "chase"; }
            WorldIntent decide(const Snapshot &s, uint8_t self) override
            {
                WorldIntent w;
                if (s.setPiece != 0u) // restarts: tap CROSS (a short pass) so a kick-off/throw-in of ours goes on
                {
                    shootHold_ = 0;
                    if ((s.tick % 40u) < 4u)
                        w.buttons = 0x4000u;
                    return w;
                }
                if (self < 1u || self > 22u)
                    return w;
                const PlayerSnap &me = s.p[self];
                if (shootHold_ > 0) // a shot under way: keep SQUARE down (the power bar), aim at the goal
                {
                    --shootHold_;
                    w.dx = me.goalDir * kGoalX - me.x;
                    w.dz = -me.z;
                    w.buttons = shootHold_ > 0 ? 0x8000u : 0u;
                    return w;
                }
                if (s.feetOwner == self)
                {
                    const float gx = me.goalDir * kGoalX;
                    w.dx = gx - me.x;
                    w.dz = -me.z;
                    if (std::fabs(gx - me.x) < kShootRange && std::fabs(me.z) < 6000.0f)
                    {
                        shootHold_ = 10; // ~ a third of the power bar
                        w.buttons = 0x8000u;
                        ++shots;
                        std::fprintf(stderr, "[modai] tick %llu: player %u shoots from x=%.0f z=%.0f (goal x=%.0f)\n",
                                     (unsigned long long)s.tick, self, me.x, me.z, gx);
                    }
                    return w;
                }
                // to the ball, a little ahead of it when it rolls
                const float lead = s.ball.state == 2u || s.ball.state == 1u ? float(s.ball.speed) / 256.0f * 6.0f : 0.0f;
                const float a = float(s.ball.dir) * (6.2831853f / 65536.0f);
                const float bx = s.ball.x + lead * std::cos(a), bz = s.ball.z - lead * std::sin(a);
                w.dx = bx - me.x;
                w.dz = bz - me.z;
                if (w.dx * w.dx + w.dz * w.dz > 1500.0f * 1500.0f)
                    w.buttons |= 0x0800u; // R1: dash when far
                return w;
            }
            uint64_t shots = 0;

        private:
            int shootHold_ = 0;
        };

        // ---- the host side: snapshot, calibration, the virtual pad
        struct State
        {
            int pad = 0, port = 0, slot = 0;
            uint64_t logEvery = 25;
            std::unique_ptr<ChasePolicy> policy;
            Snapshot snap;
            // calibration: the player's displacement for stick right (a) and stick down (b), world (x, z)
            int calPhase = 0; // 0 none, 1 right, 2 down, 3 done
            uint32_t calTicks = 0;
            uint8_t calId = 0;
            uint16_t calQuarter = 0xFFFFu;
            float cx0 = 0, cz0 = 0;
            float ax = 1, az = 0, bx = 0, bz = 1;
            // stats
            uint64_t driven = 0, touches = 0, ownTicks = 0;
            uint8_t lastTouchSeen = 0;
            int16_t gl = 0, gr = 0;
            double distSum = 0;
            uint64_t distN = 0;
        };
        State *g = nullptr;

        void sendPad(float sx, float sy, uint16_t buttons)
        {
            auto ax = [](float v) {
                v = std::fmax(-1.0f, std::fmin(1.0f, v));
                return uint8_t(std::lround(127.5f + v * 127.5f));
            };
            ps2_stubs::setPadOverrideStateFor(g->port, g->slot, uint16_t(~buttons), ax(sx), ax(sy), 0x80u, 0x80u);
        }

        // world direction -> stick, through the measured matrix [a b] (columns = world displacement per stick axis)
        void worldToStick(float dx, float dz, float &sx, float &sy)
        {
            sx = sy = 0;
            const float n = std::sqrt(dx * dx + dz * dz);
            if (n < 1.0f)
                return;
            const float det = g->ax * g->bz - g->bx * g->az;
            if (std::fabs(det) < 1e-6f)
                return;
            float u = (g->bz * dx - g->bx * dz) / det, v = (-g->az * dx + g->ax * dz) / det;
            const float m = std::fmax(std::fabs(u), std::fabs(v));
            sx = u / m;
            sy = v / m;
        }

        // the calibration step; true while it drives the pad
        bool calibrate(const Snapshot &s, uint8_t self)
        {
            if (g->calPhase == 3 && s.cameraQuarter == g->calQuarter)
                return false;
            if (s.setPiece != 0u || self < 1u || self > 22u)
                return false;
            const PlayerSnap &me = s.p[self];
            if (g->calPhase == 0 || g->calPhase == 3 || self != g->calId)
            {
                g->calPhase = 1;
                g->calTicks = 0;
                g->calId = self;
                g->calQuarter = s.cameraQuarter;
            }
            ++g->calTicks;
            if (g->calTicks == 12u) // after the start of the run
            {
                g->cx0 = me.x;
                g->cz0 = me.z;
            }
            if (g->calTicks == 42u)
            {
                const float dx = me.x - g->cx0, dz = me.z - g->cz0, n = std::sqrt(dx * dx + dz * dz);
                if (n < 50.0f) // did not move (e.g. held by an action): start again
                {
                    std::fprintf(stderr, "[modai] calibration phase %d: player %u moved only %.0f: again\n", g->calPhase, self, n);
                    g->calTicks = 0;
                    return true;
                }
                if (g->calPhase == 1)
                {
                    g->ax = dx / n;
                    g->az = dz / n;
                    g->calPhase = 2;
                    g->calTicks = 0;
                }
                else
                {
                    g->bx = dx / n;
                    g->bz = dz / n;
                    g->calPhase = 3;
                    std::fprintf(stderr, "[modai] calibration (player %u, camera quarter 0x%04x): stick right -> world (%.2f, %.2f), stick down -> world (%.2f, %.2f)\n",
                                 self, s.cameraQuarter, g->ax, g->az, g->bx, g->bz);
                    return false;
                }
            }
            if (g->calPhase == 1)
                sendPad(1.0f, 0.0f, 0u);
            else
                sendPad(0.0f, 1.0f, 0u);
            return true;
        }

        rewrite::Result tick(rewrite::Guest &guest)
        {
            const uint8_t *ram = guest.rdram();
            Snapshot &s = g->snap;
            ++s.tick;
            takeSnapshot(ram, s);
            const uint8_t self = rd<uint8_t>(ram, kCursors + uint32_t(g->pad) * 0x28u + 0x10u);
            const bool inMatch = rd<uint8_t>(ram, kCursors + uint32_t(g->pad) * 0x28u) != 0xFFu;
            if (!inMatch)
                return rewrite::Result::Declined;
            if (!calibrate(s, self))
            {
                const WorldIntent w = g->policy->decide(s, self);
                float sx = 0, sy = 0;
                worldToStick(w.dx, w.dz, sx, sy);
                sendPad(sx, sy, w.buttons);
                ++g->driven;
            }
            // stats and trace
            if (s.lastTouch != g->lastTouchSeen)
            {
                if (s.lastTouch == self && self >= 1u && self <= 22u)
                {
                    ++g->touches;
                    std::fprintf(stderr, "[modai] tick %llu: touch by our player %u at x=%.0f z=%.0f\n", (unsigned long long)s.tick, self,
                                 s.p[self].x, s.p[self].z);
                }
                g->lastTouchSeen = s.lastTouch;
            }
            if (s.goalsLeft != g->gl || s.goalsRight != g->gr)
            {
                std::fprintf(stderr, "[modai] tick %llu: score %d-%d (last touch %u)\n", (unsigned long long)s.tick, s.goalsLeft, s.goalsRight,
                             s.lastTouch);
                g->gl = s.goalsLeft;
                g->gr = s.goalsRight;
            }
            if (self >= 1u && self <= 22u && s.setPiece == 0u)
            {
                const PlayerSnap &me = s.p[self];
                const float d = std::sqrt((me.x - s.ball.x) * (me.x - s.ball.x) + (me.z - s.ball.z) * (me.z - s.ball.z));
                g->distSum += d;
                ++g->distN;
                if (s.feetOwner == self)
                    ++g->ownTicks;
            }
            if (s.tick % g->logEvery == 0u && self >= 1u && self <= 22u)
            {
                const PlayerSnap &me = s.p[self];
                const float d = std::sqrt((me.x - s.ball.x) * (me.x - s.ball.x) + (me.z - s.ball.z) * (me.z - s.ball.z));
                std::fprintf(stderr,
                             "[modai] t=%llu %02d:%02d %d-%d sp=%u cam=%04x self=%u ctl=%u cls=%u pos=(%.0f,%.0f) ball=(%.0f,%.0f,%.0f st%u) d=%.0f own=%u\n",
                             (unsigned long long)s.tick, s.minutes, s.seconds, s.goalsLeft, s.goalsRight, s.setPiece, s.cameraQuarter, self,
                             me.controller, me.actionClass, me.x, me.z, s.ball.x, s.ball.y, s.ball.z, s.ball.state, d, s.feetOwner);
            }
            return rewrite::Result::Declined; // the original 0xAD0A20 runs now, untouched
        }

        void report()
        {
            if (!g)
                return;
            std::fprintf(stderr, "[modai] summary: %llu ticks seen, %llu driven by the policy, %llu touches, %llu shots, %llu ticks with the ball, mean distance to the ball %.0f (open play)\n",
                         (unsigned long long)g->snap.tick, (unsigned long long)g->driven, (unsigned long long)g->touches,
                         (unsigned long long)g->policy->shots, (unsigned long long)g->ownTicks, g->distN ? g->distSum / double(g->distN) : 0.0);
        }

        struct Registrar
        {
            Registrar()
            {
                const char *e = std::getenv("PES6_MODAI");
                if (!e || !*e || std::strcmp(e, "0") == 0)
                    return;
                g = new State;
                g->pad = std::atoi(e);
                if (g->pad < 0 || g->pad > 7)
                    g->pad = 0;
                // PES6's controller order (ps2_runtime.cpp's pad script): 1 = 1A, 2 = 2A, 3-5 = 1B-1D, 6-8 = 2B-2D
                static const int kPort[8] = {0, 1, 0, 0, 0, 1, 1, 1}, kSlot[8] = {0, 0, 1, 2, 3, 1, 2, 3};
                g->port = kPort[g->pad];
                g->slot = kSlot[g->pad];
                if (const char *l = std::getenv("PES6_MODAI_LOG"))
                    g->logEvery = std::max<uint64_t>(1u, std::strtoull(l, nullptr, 10));
                g->policy = std::make_unique<ChasePolicy>();
                rewrite::Rewrite r{"ModAi_VirtualPad (wraps Pes6Players_ControlTick)", "modai", 0x00AD0A20u, &tick, false, 0, 0, 0, 0, {}};
                r.image = "game";
                rewrite::add(r);
                std::atexit(report);
                std::fprintf(stderr, "[modai] PES6_MODAI: pad %d (port %d slot %d), policy %s; needs PES6_REWRITE=modai\n", g->pad, g->port,
                             g->slot, g->policy->name());
            }
        };
        Registrar g_registrar;
    }
}
