// Match state reader (see pes6_state.h and docs/MEMORY_MAP.md).
#include "pes6_state.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "Stubs/Pad.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <zlib.h>

namespace pes6
{
    namespace
    {
        PS2Runtime::RecompiledFunction g_frameOrig = nullptr;
        uint32_t g_frame = 0;

        std::ofstream g_json;
        uint32_t g_jsonEvery = 1;
        bool g_jsonAll = false;

        std::string g_ramDir;
        uint64_t g_ramFrom = 0, g_ramTo = 0, g_ramEvery = 0;
        uint32_t g_ramBurst = 1;
        uint64_t g_ramNextVb = 0;
        uint32_t g_ramBurstLeft = 0;

        uint64_t g_logFrom = 0, g_logTo = 0;

        // PES6_STATE_MATCHREL=1: every window above counts frame starts since the match scene (scene stack level 0 =
        // 8) began, instead of vblanks; nothing fires before the match.
        bool g_matchRel = false;
        uint64_t g_matchStart = 0; // g_frame at the first match frame start, 0 = not yet

        // PES6_STATE_POKE=<vb from>:<vb to>:<hex addr>:<size 1|2|4|f>:<value>[;...]: write a value at every frame start
        // in the window (verification experiments: e.g. a score byte shows on the HUD).
        struct Poke { uint64_t from, to; uint32_t addr; char size; double value; };
        Poke g_pokes[16];
        int g_pokeCount = 0;
        bool g_replaySkip = false; // PES6_REPLAY_SKIP

        void applyPokes(uint8_t *ram, uint64_t vb)
        {
            for (int i = 0; i < g_pokeCount; ++i)
            {
                const Poke &p = g_pokes[i];
                if (vb < p.from || vb > p.to)
                    continue;
                uint8_t *d = ram + (p.addr & 0x01FFFFFFu);
                if (p.size == '1') { const uint8_t v = (uint8_t)(int64_t)p.value; *d = v; }
                else if (p.size == '2') { const uint16_t v = (uint16_t)(int64_t)p.value; std::memcpy(d, &v, 2); }
                else if (p.size == '4') { const uint32_t v = (uint32_t)(int64_t)p.value; std::memcpy(d, &v, 4); }
                else if (p.size == 'f') { const float v = (float)p.value; std::memcpy(d, &v, 4); }
            }
        }

        inline uint32_t rd32(const uint8_t *ram, uint32_t a) { uint32_t v; std::memcpy(&v, ram + (a & 0x01FFFFFCu), 4); return v; }
        inline float rdf(const uint8_t *ram, uint32_t a) { float v; std::memcpy(&v, ram + (a & 0x01FFFFFCu), 4); return v; }

        void dumpRam(const uint8_t *rdram, uint64_t vb)
        {
            // gzip (level 1): a match RAM image compresses from 32 MiB to a few MiB
            char name[1024];
            std::snprintf(name, sizeof(name), "%s/ram_vb%06llu_f%06u.bin.gz", g_ramDir.c_str(), (unsigned long long)vb, g_frame);
            if (gzFile f = gzopen(name, "wb1"))
            {
                gzwrite(f, rdram, PS2_RAM_SIZE);
                gzclose(f);
                std::fprintf(stderr, "[pes6:state] ram dump %s\n", name);
            }
        }

        void frameStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            ++g_frame;
            const uint64_t realVb = rt->eeScheduler().currentVSyncTick();
            // PES6_REPLAY_SKIP=1 (study runs, CPU vs CPU): after a goal the replay viewer (match state 0xCBBDE0: level 0 = 4,
            // level 1 = 12, level 2 = 2) waits for START, which no script can time; press START (pad 0) for 6 vblanks
            // every 60 while it is open. START in play would open the pause menu, so only there.
            if (g_replaySkip)
            {
                static bool pressing = false;
                static uint64_t until = 0, next = 0;
                const bool viewer = rdram[0xCBBDE0u] == 4u && rdram[0xCBBDE1u] == 12u && rdram[0xCBBDE2u] == 2u;
                // the half-time screen, (4, 12, 1, 8) (docs/GAME_RULES.md §8), at half time and at full time: it waits for START too
                const bool halfTime = rdram[0xCBBDE0u] == 4u && rdram[0xCBBDE1u] == 12u && rdram[0xCBBDE2u] == 1u &&
                                      rdram[0xCBBDE3u] == 8u;
                if (pressing && realVb >= until)
                {
                    ps2_stubs::clearPadOverrideState();
                    pressing = false;
                    next = realVb + 54u;
                }
                else if (!pressing && (viewer || halfTime) && realVb >= next)
                {
                    const unsigned bit = 3u; // START in both (half time: seen live, CROSS and CIRCLE do nothing there)
                    ps2_stubs::setPadOverrideStateFor(0, 0, static_cast<uint16_t>(~(1u << bit)), 0x80u, 0x80u, 0x80u, 0x80u);
                    pressing = true;
                    until = realVb + 6u;
                    std::fprintf(stderr, "[pes6:state] %s: vb%llu %s\n", viewer ? "replay viewer" : "half time",
                                 (unsigned long long)realVb, "START");
                }
            }
            if (g_matchStart == 0u && rd32(rdram, 0x00510FD0u) == 8u)
            {
                g_matchStart = g_frame;
                std::fprintf(stderr, "[pes6:state] match scene starts: frame %u vb %llu\n", g_frame, (unsigned long long)realVb);
            }
            // window clock: vblanks, or (PES6_STATE_MATCHREL) frame starts since the match began (none before)
            const uint64_t vb = !g_matchRel ? realVb : (g_matchStart ? g_frame - g_matchStart + 1u : 0u);
            if (g_logTo != 0u && vb >= g_logFrom && vb <= g_logTo)
                std::fprintf(stderr, "[pes6:state] frame %u vb %llu window %llu\n", g_frame, (unsigned long long)realVb, (unsigned long long)vb);
            if (!g_ramDir.empty() && vb >= g_ramFrom && vb <= g_ramTo)
            {
                if (vb >= g_ramNextVb)
                {
                    g_ramBurstLeft = g_ramBurst;
                    g_ramNextVb = vb - (vb - g_ramFrom) % g_ramEvery + g_ramEvery; // from, from + every, ...
                }
                if (g_ramBurstLeft != 0u)
                {
                    --g_ramBurstLeft;
                    dumpRam(rdram, realVb);
                }
            }
            applyPokes(rdram, vb);
            if (g_json.is_open() && (g_frame % g_jsonEvery) == 0u)
            {
                MatchState s{};
                readState(rdram, s);
                s.frame = g_frame;
                s.vblank = realVb;
                if (s.live || g_jsonAll)
                {
                    writeStateJson(g_json, s);
                    g_json << '\n';
                }
            }
            g_frameOrig(rdram, ctx, rt);
        }
    }

    namespace
    {
        // Addresses (SLES-54203; see docs/MEMORY_MAP.md)
        constexpr uint32_t kSceneStack = 0x00510FD0u;     // {u32 id, u32 frames} x 3
        constexpr uint32_t kPlayers = 0x0058E5B0u;        // Pes6MatchPlayers, 23 x 0x240, index = id % 23
        constexpr uint32_t kPlayerStride = 0x240u;
        constexpr uint32_t kSquads = 0x00592980u;         // Pes6MatchSquads: [2][32] x 0x348
        constexpr uint32_t kSquadStride = 0x348u;
        constexpr uint32_t kBallPtr = 0x003E7574u;        // Pes6Ball_Current
        constexpr uint32_t kPadCursor = 0x00592800u;      // 8 x 0x28, +0x10 = controlled player id
        constexpr uint32_t kMatchHz = 0x00591BE4u;

        inline uint8_t rd8(const uint8_t *ram, uint32_t a) { return ram[a & 0x01FFFFFFu]; }
        inline uint16_t rd16(const uint8_t *ram, uint32_t a) { uint16_t v; std::memcpy(&v, ram + (a & 0x01FFFFFEu), 2); return v; }
        inline Vec3 rdv(const uint8_t *ram, uint32_t a) { return {rdf(ram, a), rdf(ram, a + 4), rdf(ram, a + 8)}; }
        inline void rdm(const uint8_t *ram, uint32_t a, float m[4][4])
        {
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    m[r][c] = rdf(ram, a + (r * 4 + c) * 4);
        }
        // planar velocity from a 1/256-unit speed and a 16-bit angle (z axis points the other way: angle = atan2(-dz, dx))
        inline void planar(int32_t speed, uint16_t dir, float step, float &vx, float &vz)
        {
            const float a = (float)dir * (6.28318530718f / 65536.0f);
            const float v = (float)speed / 256.0f * step;
            vx = v * std::cos(a);
            vz = -v * std::sin(a);
        }
    }

    void readState(const uint8_t *ram, MatchState &s)
    {
        // Read the game's rate so offline RAM dumps work without a scheduler.
        const float step = rd8(ram, kMatchHz) == 60u ? 1.0f : 1.2f;
        s.scene = rd32(ram, kSceneStack);
        s.live = s.scene == 8u;
        s.matchFrame = rd32(ram, 0x00591DC4u);
        s.half = rd8(ram, 0x00591DCDu);
        s.clockRemaining = rd32(ram, 0x00591E0Cu);
        s.clockExtra = (int16_t)rd16(ram, 0x00591E10u);
        s.score[0] = rd8(ram, 0x00591EF8u);
        s.score[1] = rd8(ram, 0x00591EF9u);
        s.teamId[0] = rd16(ram, 0x00591BB0u);
        s.teamId[1] = rd16(ram, 0x00591BB2u);
        for (int p = 0; p < 8; ++p)
            s.padPlayer[p] = rd8(ram, kPadCursor + p * 0x28u + 0x10u);

        for (int i = 0; i < 22; ++i)
        {
            PlayerState &pl = s.players[i];
            const uint32_t a = kPlayers + (uint32_t)(i + 1) * kPlayerStride;
            pl.id = (uint8_t)(i + 1);
            pl.slot = rd8(ram, a + 0x11u);
            pl.team = rd8(ram, a + 0x12u);
            const uint32_t sq = kSquads + (uint32_t)(pl.team & 1u) * 32u * kSquadStride + (uint32_t)(pl.slot & 31u) * kSquadStride;
            pl.shirt = (uint8_t)(rd8(ram, sq + 0x10u) + 1u);
            pl.dbId = rd16(ram, sq + 0x46u);
            pl.energy = (float)rd32(ram, sq + 0xD8u) / 65536.0f;
            pl.pos = rdv(ram, a + 0xE0u);
            pl.speed = (int32_t)rd32(ram, a + 0x1Cu);
            pl.heading = rd16(ram, a + 0x26u);
            pl.moveDir = rd16(ram, a + 0x28u);
            planar(pl.speed, pl.moveDir, step, pl.vel.x, pl.vel.z);
            pl.vel.y = 0.0f;
            pl.controller = rd8(ram, a + 0x47u);
            const uint32_t info = rd32(ram, a + 0x04u);
            const uint32_t rec = info ? rd32(ram, info) : 0u;
            pl.model = rec ? rd32(ram, rec + 0x10u) : 0u;
        }

        const uint32_t b = rd32(ram, kBallPtr);
        if (b != 0u && b < 0x02000000u)
        {
            BallState &bl = s.ball;
            bl.pos = rdv(ram, b + 0x10u);
            bl.vy = rdf(ram, b + 0x30u);
            bl.speed = (int32_t)rd32(ram, b + 0x50u);
            bl.dir = rd16(ram, b + 0x58u);
            bl.spin = (int32_t)rd32(ram, b + 0x74u);
            bl.state = rd8(ram, b + 0x62u);
            bl.lastTouch = rd8(ram, b + 0x96u);
            planar(bl.speed, bl.dir, step, bl.vel.x, bl.vel.z);
            bl.vel.y = bl.vy / 256.0f * step;
        }

        rdm(ram, 0x003FB230u, s.camera.worldToView);
        rdm(ram, 0x003FB2B0u, s.camera.worldToScreen);
        s.camera.eye = rdv(ram, 0x00520590u);
        s.camera.target = rdv(ram, 0x005205A0u);
        s.camera.focal = rdf(ram, 0x003FB0F0u);
    }

    namespace
    {
        // JSON has no NaN/Inf: write null for those (a torn or uninitialised value)
        void jf(std::ostream &os, float f, const char *fmt)
        {
            char b[48];
            if (!std::isfinite(f))
                os << "null";
            else
            {
                std::snprintf(b, sizeof(b), fmt, f);
                os << b;
            }
        }
        void jv(std::ostream &os, const Vec3 &v)
        {
            os << '[';
            jf(os, v.x, "%.2f");
            os << ',';
            jf(os, v.y, "%.2f");
            os << ',';
            jf(os, v.z, "%.2f");
            os << ']';
        }
        void jm(std::ostream &os, const float m[4][4])
        {
            os << '[';
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                {
                    if (r | c)
                        os << ',';
                    jf(os, m[r][c], "%.7g");
                }
            os << ']';
        }
    }

    void writeStateJson(std::ostream &os, const MatchState &s)
    {
        char b[512];
        std::snprintf(b, sizeof(b),
                      "{\"frame\":%u,\"vblank\":%llu,\"scene\":%u,\"live\":%s,\"matchFrame\":%u,\"half\":%u,\"clockRemaining\":%u,"
                      "\"clockExtra\":%d,\"score\":[%u,%u],\"teamId\":[%u,%u],\"padPlayer\":[",
                      s.frame, (unsigned long long)s.vblank, s.scene, s.live ? "true" : "false", s.matchFrame, s.half,
                      s.clockRemaining, s.clockExtra, s.score[0], s.score[1], s.teamId[0], s.teamId[1]);
        os << b;
        for (int p = 0; p < 8; ++p)
            os << (p ? "," : "") << (unsigned)s.padPlayer[p];
        os << "],\"players\":[";
        for (int i = 0; i < 22; ++i)
        {
            const PlayerState &p = s.players[i];
            std::snprintf(b, sizeof(b),
                          "%s{\"id\":%u,\"team\":%u,\"slot\":%u,\"shirt\":%u,\"dbId\":%u,\"controller\":%u,\"speed\":%d,"
                          "\"moveDir\":%u,\"heading\":%u,\"energy\":%.3f,\"model\":%u,\"pos\":",
                          i ? "," : "", p.id, p.team, p.slot, p.shirt, p.dbId, p.controller, p.speed, p.moveDir, p.heading,
                          p.energy, p.model);
            os << b;
            jv(os, p.pos);
            os << ",\"vel\":";
            jv(os, p.vel);
            os << '}';
        }
        std::snprintf(b, sizeof(b), "],\"ball\":{\"state\":%u,\"lastTouch\":%u,\"speed\":%d,\"dir\":%u,\"spin\":%d,\"pos\":",
                      s.ball.state, s.ball.lastTouch, s.ball.speed, s.ball.dir, s.ball.spin);
        os << b;
        jv(os, s.ball.pos);
        os << ",\"vel\":";
        jv(os, s.ball.vel);
        os << "},\"camera\":{\"eye\":";
        jv(os, s.camera.eye);
        os << ",\"target\":";
        jv(os, s.camera.target);
        os << ",\"focal\":";
        jf(os, s.camera.focal, "%.6g");
        os << ",\"worldToView\":";
        jm(os, s.camera.worldToView);
        os << ",\"worldToScreen\":";
        jm(os, s.camera.worldToScreen);
        os << "}}";
    }

    void installState(PS2Runtime &runtime)
    {
        if (const char *p = std::getenv("PES6_STATE_DUMP"))
        {
            g_json.open(p, std::ios::out | std::ios::trunc);
            if (const char *e = std::getenv("PES6_STATE_EVERY"))
                g_jsonEvery = std::max(1u, (uint32_t)std::strtoul(e, nullptr, 10));
            g_jsonAll = std::getenv("PES6_STATE_ALL") != nullptr;
        }
        if (const char *p = std::getenv("PES6_STATE_RAMDUMP"))
        {
            std::string s(p);
            const size_t c = s.find(',');
            g_ramDir = s.substr(0, c);
            unsigned long long a = 0, b = 0, e = 50;
            unsigned burst = 1;
            if (c != std::string::npos)
                std::sscanf(s.c_str() + c + 1, "%llu,%llu,%llu,%u", &a, &b, &e, &burst);
            g_ramFrom = a; g_ramTo = b; g_ramEvery = e ? e : 50; g_ramBurst = burst ? burst : 1;
            g_ramNextVb = a;
        }
        if (const char *p = std::getenv("PES6_STATE_LOG"))
        {
            unsigned long long a = 0, b = 0;
            std::sscanf(p, "%llu,%llu", &a, &b);
            g_logFrom = a; g_logTo = b;
        }
        g_matchRel = std::getenv("PES6_STATE_MATCHREL") != nullptr;
        if (const char *p = std::getenv("PES6_STATE_POKE"))
        {
            std::string all(p);
            size_t pos = 0;
            while (pos < all.size() && g_pokeCount < 16)
            {
                size_t end = all.find(';', pos);
                if (end == std::string::npos) end = all.size();
                unsigned long long a = 0, b = 0;
                unsigned addr = 0;
                char size = '4';
                double value = 0;
                if (std::sscanf(all.substr(pos, end - pos).c_str(), "%llu:%llu:%x:%c:%lf", &a, &b, &addr, &size, &value) == 5)
                    g_pokes[g_pokeCount++] = {a, b, addr, size, value};
                pos = end + 1;
            }
        }
        g_replaySkip = std::getenv("PES6_REPLAY_SKIP") != nullptr;
        if (!g_json.is_open() && g_ramDir.empty() && g_logTo == 0u && g_pokeCount == 0 && !g_replaySkip)
            return;
        if (!runtime.hasFunction(0x001210E0u))
        {
            std::cerr << "[pes6:state] frame start 0x1210E0 not found; state reader off" << std::endl;
            return;
        }
        g_frameOrig = runtime.lookupFunction(0x001210E0u);
        runtime.replaceFunction(0x001210E0u, frameStart);
        std::cerr << "[pes6:state] hooked frame start 0x1210E0" << (g_json.is_open() ? " (JSON dump on)" : "")
                  << (g_ramDir.empty() ? "" : " (RAM dumps on)") << std::endl;
    }

    void shutdownState()
    {
        if (g_json.is_open())
            g_json.close();
    }
}
