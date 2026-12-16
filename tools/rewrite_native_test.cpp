// Standalone fixtures using the aistudy objects. No ROM, emulator or renderer.
#include "../recomp/game/rewrite.cpp"
#include "../recomp/game/game_types.h"
#include <array>

namespace
{
    using namespace pes6::rewrite;
    using namespace pes6::game;
    constexpr uint32_t top = 0x1FE0000, gp = 0x3EF370, bank = 0x600000, table = 0x620000;
    constexpr uint32_t cursor = 0x43C880 + 0xC080C, bone = 0x640000;
    constexpr uint32_t player = kMatchPlayers + kMatchPlayerSize;
    uint64_t cycles = 0, end = 1000000000;
    uint32_t gif = 0;
    std::atomic<uint64_t> deadline{0};
    std::atomic<bool> pending{false}, stop{false};

    void require(bool ok, int line)
    {
        if (ok) return;
        std::fprintf(stderr, "fixture failed at line %d\n", line);
        std::exit(1);
    }
#define CHECK(expr) require((expr), __LINE__)

    RewriteFn previous(uint32_t pc)
    {
        for (const auto &r : registry()) if (r.addr == pc) return r.run;
        std::exit(2);
    }
    NativeVariant &variant(uint32_t pc)
    {
        if (auto *v = nativeMatch(pc)) return *v;
        if (auto *v = nativeTables(pc)) return *v;
        if (auto *v = nativeClock(pc)) return *v;
        std::exit(3);
    }

    struct Fixture
    {
        std::vector<uint8_t> ram = std::vector<uint8_t>(PS2_RAM_SIZE);
        R5900Context ctx{};
        Fixture()
        {
            for (int i = 1; i < 32; ++i) std::memset(&ctx.r[i], i * 7, 16);
            SET_GPR_S32(&ctx, 28, gp);
            SET_GPR_S32(&ctx, 29, top);
            SET_GPR_S32(&ctx, 31, 0x123450);
            guestWrite(ram.data(), gp - 32420, bank);
            guestWrite(ram.data(), bank + 0x4824, table);
            guestWrite(ram.data(), table + 204 * 4, int32_t(-5));
            guestWrite(ram.data(), cursor + 4, 0x440000u);
            guestWrite(ram.data(), player + offsetof(MatchPlayer, info), 0x58DA30u);
            ram[0x58DA30 + 44] = ram[0x592980 + 0xD4] = 1;
            guestWrite(ram.data(), table + 1024, std::array<int16_t, 4>{-32768, 0, 1, 32767});
            guestWrite(ram.data(), table + 1032, std::array<int16_t, 4>{32767, 1, 0, -32768});
            guestWrite(ram.data(), 0x3D2880, std::array<uint32_t, 7>{
                0x1CD7C8, 0x1CD7D4, 0x1CD7E8, 0x1CD7F8, 0x1CD80C, 0x1CD820, 0x1CD834});
            guestWrite(ram.data(), 0x3D2670 + 2 * 128, int16_t(4096));
        }

        void setup(uint32_t pc, uint32_t i)
        {
            switch (pc)
            {
            case 0x130A50:
                guestWrite(ram.data(), 0x3FB788, table + 1024);
                guestWrite(ram.data(), 0x3FB78C, table + 1032);
                SET_GPR_U64(&ctx, 4, bone);
                break;
            case 0x1398B0:
                guestWrite(ram.data(), cursor, 0x43C880u);
                SET_GPR_U64(&ctx, 4, i & 255);
                break;
            case 0xBDB8B0:
                ram[player + offsetof(MatchPlayer, actionClass)] = uint8_t(i);
                SET_GPR_U64(&ctx, 4, player);
                break;
            default:
                SET_GPR_U64(&ctx, 4, i * 179u);
                SET_GPR_U64(&ctx, 5, i * 5u);
            }
        }

        Result run(RewriteFn fn)
        {
            Guest g(ram.data(), &ctx, nullptr);
            return fn(g);
        }
        void reject(uint32_t pc)
        {
            const auto before = ctx;
            const auto memory = ram;
            const auto time = cycles;
            CHECK(run(variant(pc).run) == Result::Declined);
            CHECK(!compareCtx(before, ctx, 0).any() && before.branch_pc == ctx.branch_pc);
            CHECK(memory == ram && time == cycles);
        }
        double measure(uint32_t pc, RewriteFn fn, uint64_t &sum)
        {
            constexpr int calls = 500000;
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < calls; ++i)
            {
                setup(pc, i);
                CHECK(run(fn) == Result::Done);
                sum += GPR_U32((&ctx), 2);
            }
            return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / calls;
        }
    };

    void measure(uint32_t pc)
    {
        Fixture a, b;
        const auto old = previous(pc), now = variant(pc).run;
        for (unsigned i : {0, 1, 127, 128, 129, 255, 32768, 65535})
        {
            a.setup(pc, i);
            b.setup(pc, i);
            CHECK(a.run(old) == Result::Done && b.run(now) == Result::Done);
            const auto diff = compareCtx(a.ctx, b.ctx, 0);
            if (diff.any()) std::fprintf(stderr, "%X %s %s\n", pc, diff.result.c_str(), diff.scratch.c_str());
            CHECK(!diff.any() && a.ram == b.ram);
        }
        std::array<double, 9> first, second;
        for (int i = -1; i < int(first.size()); ++i)
        {
            uint64_t x = 0, y = 0;
            const auto j = i < 0 ? 0 : i;
            if (i % 2 == 0) first[j] = a.measure(pc, old, x);
            second[j] = b.measure(pc, now, y);
            if (i % 2) first[j] = a.measure(pc, old, x);
            CHECK(x == y);
            if (i >= 0) std::printf("%X pair %d %.3f %.3f\n", pc, i + 1, first[j], second[j]);
        }
        std::sort(first.begin(), first.end());
        std::sort(second.begin(), second.end());
        std::printf("%X median %.3f -> %.3f ns/call\n", pc, first[4], second[4]);
    }

    // Full forecast calls. The match window usually stops in the sample loop.
    void forecasts()
    {
        constexpr uint32_t ball = 0x680000;
        Fixture a;
        auto *ram = a.ram.data();
        guestWrite(ram, kBallPtr, ball);
        guestWrite(ram, bank, 1.0f);
        guestWrite(ram, ball + offsetof(Pes6Ball, pos), std::array<float, 3>{42.0f, 9.0f, -21.0f});
        guestWrite(ram, ball + offsetof(Pes6Ball, speed), 75u);
        guestWrite(ram, ball + offsetof(Pes6Ball, vy), -8.0f);
        guestWrite(ram, ball + offsetof(Pes6Ball, dir), uint16_t(0xCAFE));
        guestWrite(ram, ball + 0x1452, uint16_t(0x1234));
        SET_GPR_U64(&a.ctx, 4, 0);
        Fixture b = a;
        CHECK(a.run(previous(0x284EA0)) == Result::Done);
        CHECK(b.run(variant(0x284EA0).run) == Result::Done);
        CHECK(!compareCtx(a.ctx, b.ctx, 0).any() && a.ram == b.ram);

        int slot = 1;
        for (auto pc : {0x285100, 0x2DCA30})
        {
            variant(pc).slot = slot;
            g_ps2RecompiledFunctionTable[(pc - g_ps2RecompiledFunctionTableBase) >> 2] = kSlotFns[slot++];
        }
        const auto start = cycles;
        const auto mark = g_ps2xDispatchHistory.next;
        SET_GPR_U64(&a.ctx, 4, 1);
        CHECK(a.run(variant(0x284EA0).run) == Result::Done);
        CHECK(cycles == start + 11 * 32 + 2 * 8 && a.ctx.pc == 0x123450);
        CHECK(g_ps2xDispatchHistory.pcs[mark] == 0x285100);
        CHECK(g_ps2xDispatchHistory.pcs[(mark + 1) & 63] == 0x2DCA30);
        CHECK(guestRead<float>(ram, ball + 0x47C) == 42 && guestRead<float>(ram, ball + 0x7FC) == -28);
        CHECK(guestRead<float>(ram, ball + 0xB7C) == -21 && guestRead<uint16_t>(ram, ball + 0xEFC) == 0xCAFE);
        CHECK(!guestRead<int32_t>(ram, ball + 0xFC) && !guestRead<int32_t>(ram, ball + 0x10BC));
        CHECK(guestRead<uint16_t>(ram, ball + 0x1452) == 0x1234);
        CHECK(guestRead<int32_t>(ram, ball + offsetof(Pes6Ball, speed)) == 75);
        guestWrite(ram, gp - 21936, 1u);
        a.reject(0x285100);
        std::puts("Zero and one sample forecasts, dispatch history and replay rejection passed");
    }

    void exceptions()
    {
        Fixture f;
        auto *c = &f.ctx;
        f.setup(0xBDB8B0, 0);
        f.ram[0x591C09] = 5;
        f.reject(0xBDB8B0);
        f.reject(0xBDB730);
        f.setup(0x130A50, 0);
        guestWrite(f.ram.data(), 0x3FB788, bone + 128);
        f.reject(0x130A50);
        guestWrite(f.ram.data(), 0x3FB788, uint32_t(PS2_RAM_SIZE - 7));
        f.reject(0x130A50);
        f.setup(0x1398B0, 128);
        guestWrite(f.ram.data(), cursor + 4, 0x43C8FFu);
        f.reject(0x1398B0);
        SET_GPR_U64(c, 4, 225);
        f.reject(0x284EA0);
        f.reject(0x2B9280);
        SET_GPR_S32(c, 4, -5);
        deadline = 204 * 32;
        f.reject(0x208210); // last record would hit the deadline exactly
        deadline = 204 * 32 + 1;
        CHECK(f.run(variant(0x208210).run) == Result::Done && cycles == 204 * 32);
        CHECK(GPR_U32(c, 2) == 204 && GPR_U32(c, 5) == table + 816);
        deadline = 0;
        SET_GPR_U64(c, 4, 0xFFFFFFFBu);
        CHECK(f.run(variant(0x208210).run) == Result::Done && cycles == 408 * 32);
        CHECK(GPR_U32(c, 2) == 205 && GPR_U32(c, 5) == table + 820);
        SET_GPR_S32(c, 4, INT32_MIN);
        SET_GPR_S32(c, 5, 1);
        f.reject(0x1CD6B0);
        for (int oct = 0; oct < 8; ++oct)
        {
            const bool steep = (oct + 1) & 2;
            SET_GPR_S32(c, 4, (steep ? 2 : 1) * (oct >= 4 ? -1 : 1));
            SET_GPR_S32(c, 5, (steep ? 1 : 2) * (oct >= 2 && oct <= 5 ? -1 : 1));
            CHECK(f.run(variant(0x1CD6B0).run) == Result::Done);
            CHECK(GPR_U32(c, 2) == uint32_t(oct * 8192 + 4096));
        }
        SET_GPR_S32(c, 4, 1);
        SET_GPR_S32(c, 5, 2);
        guestWrite(f.ram.data(), 0x3D2880, 0u);
        f.reject(0x1CD6B0);

        Guest g(f.ram.data(), c, nullptr);
        auto &child = variant(0x1CD6B0);
        CHECK(!g.linked(child));
        child.slot = 0;
        auto &fn = g_ps2RecompiledFunctionTable[(child.pc - g_ps2RecompiledFunctionTableBase) >> 2];
        fn = kSlotFns[0];
        CHECK(g.linked(child));
        g_entries[0].verify = true;
        CHECK(!g.linked(child));
        g_leg = Leg::Rewrite;
        CHECK(g.linked(child));
        g_leg = Leg::Original;
        CHECK(!g.linked(child));
        g_leg = Leg::None;
        g_entries[0].verify = false;
        fn = nullptr;
        CHECK(!g.linked(child));
        f.reject(0x9B34C0);
        g.backEdges(1);
        deadline = cycles + 40;
        CHECK(!g.canCharge(0, 1));
        deadline = cycles + 41;
        CHECK(g.canCharge(0, 1));
        pending = true;
        CHECK(!g.canCharge(0, 1));
        pending = false;
        deadline = 0;
        std::puts("Bounds, alias, mode, scan, angles, slot and budget checks passed");
    }
}

int main()
{
    g_ps2xCheckpointFast = {&cycles, &end, &deadline, &pending, &stop, end, 0, true, false};
    g_ps2xGifStatFastSlot = &gif;
    addLogic1Rewrites();
    addLogic2Rewrites();
    addMotionRewrites();
    addM1Rewrites();
    exceptions();
    forecasts();
    for (auto pc : {0x130A50, 0x1398B0, 0xBDB8B0, 0x9B3070, 0x9B30B0}) measure(pc);
}
