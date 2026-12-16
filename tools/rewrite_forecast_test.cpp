// Synthetic inputs, no game data. Call the translated function and its
// callees on one RAM image, then the native adapter on an independent copy.
#include "../recomp/game/rewrite.cpp"
#include "../recomp/game/game_types.h"
#include "../work/gen/main/src/main_functions.h"
#include "../work/gen/game/src/game_functions.h"

#include <array>
#include <bit>
#include <random>

namespace
{
    using namespace pes6::rewrite;
    using namespace pes6::game;
    constexpr uint32_t top = 0x1FE0000, gp = 0x3EF370, ball = 0x680000, p = ball + 0x1440;
    uint64_t cycles = 0, end = 1000000000;
    uint32_t gif = 0;
    std::atomic<uint64_t> deadline{0};
    std::atomic<bool> pending{false}, stop{false};
    int trial = 0;
    void require(bool ok, int line)
    {
        if (ok) return;
        std::fprintf(stderr, "forecast fixture %d failed at line %d\n", trial, line);
        std::exit(1);
    }
#define CHECK(expr) require((expr), __LINE__)

    auto &entry(uint32_t pc)
    {
        const auto i = (pc - g_ps2RecompiledFunctionTableBase) >> 2;
        CHECK(i < g_ps2RecompiledFunctionTableSlotCount);
        return g_ps2RecompiledFunctionTable[i];
    }

    void bindChild(NativeVariant *variant, PS2Runtime::RecompiledFunction original)
    {
        CHECK(variant);
        variant->slot = g_count++;
        g_entries[variant->slot].orig = original;
        entry(variant->pc) = kSlotFns[variant->slot];
    }

    struct Fixture
    {
        std::vector<uint8_t> ram = std::vector<uint8_t>(PS2_RAM_SIZE);
        R5900Context ctx{};
        Fixture()
        {
            for (int i = 1; i < 32; ++i) std::memset(&ctx.r[i], 7 * i, 16);
            for (int i = 0; i < 32; ++i) ctx.f[i] = 100 + i;
            SET_GPR_U64(&ctx, 28, gp);
            SET_GPR_U64(&ctx, 29, top);
            SET_GPR_U64(&ctx, 31, 0x284FD0);
            SET_GPR_U64(&ctx, 4, 1);
            constexpr uint32_t args[] = {15, 4, 8, 20, 24, 28, 16};
            for (int i = 0; i < 7; ++i) SET_GPR_U64(&ctx, 5 + i, p + args[i]);
            guestWrite(ram.data(), top, std::array<uint64_t, 4>{p, p + 12, p + 14, 0});
            guestWrite(ram.data(), kBallPtr, ball);
            guestWrite(ram.data(), 0x3D2880, std::array<uint32_t, 7>{
                0x1CD7C8, 0x1CD7D4, 0x1CD7E8, 0x1CD7F8, 0x1CD80C, 0x1CD820, 0x1CD834});
            std::mt19937 rng(100);
            for (int i = 0; i <= 256; ++i) guestWrite(ram.data(), 0x3D2670 + i * 2, int16_t(rng() % 8193));
            for (int i = 0; i < 512; ++i) guestWrite(ram.data(), 0xCB16C0 + i * 2, int16_t(rng()));
        }

        void setup(int speed, int spin, float dt, float resistance, float divisor, uint16_t heading)
        {
            auto *mem = ram.data();
            ctx.pc = 0x285100;
            ctx.f[12] = dt;
            ctx.fcr31 = (trial & 1) ? 0x800004 : 4;
            SET_GPR_U64(&ctx, 5, p + 15);
            SET_GPR_U64(&ctx, 4, 1);
            SET_GPR_U64(&ctx, 6, p + 4);
            guestWrite(mem, ball + 0xF8, resistance);
            guestWrite(mem, 0x591BF8, divisor);
            guestWrite(mem, p, int32_t(spin));
            guestWrite(mem, p + 4, int32_t(speed));
            guestWrite(mem, p + 8, -123.5f);
            guestWrite(mem, p + 12, uint16_t(101));
            ram[p + 14] = 1;
            ram[p + 15] = uint8_t(BallState::Rolling);
            guestWrite(mem, p + 16, heading);
            guestWrite(mem, p + 18, uint16_t(0xCAFE));
            guestWrite(mem, p + 20, std::array<float, 3>{-42.5f, -39.25f, 104.5f});
            std::memset(mem + top - 576, 0xA5, 576);
        }

        void airborne(float y, float vy, uint16_t curl, uint8_t side, float east, float south)
        {
            auto *mem = ram.data();
            ram[p + 15] = uint8_t(BallState::Air);
            guestWrite(mem, p + 24, y);
            guestWrite(mem, p + 8, vy);
            guestWrite(mem, p + 12, curl);
            ram[p + 14] = side;
            guestWrite(mem, 0x591C00, 1048576.0f);
            guestWrite(mem, 0x5A24B0, east);
            guestWrite(mem, 0x5A24B4, south);
            ram[0x5A24AC] = uint8_t(trial);
            ram[0x591BE4] = 50;
        }

        void reject()
        {
            const auto context = ctx;
            const auto memory = ram;
            const auto count = cycles;
            const auto mark = g_ps2xDispatchHistory.next;
            Guest g(ram.data(), &ctx, nullptr);
            CHECK(nativeForecastStep(g) == Result::Declined);
            CHECK(!compareCtx(context, ctx, 0).any() && context.branch_pc == ctx.branch_pc);
            CHECK(memory == ram && count == cycles && g_ps2xDispatchHistory.next == mark);
        }
    };

    void compare(Fixture &a, Fixture &b, PS2Runtime &runtime)
    {
        cycles = 0;
        g_ps2xDispatchHistory = {};
        g_ps2xDispatchHistory.next = trial & 63;
        g_leg = Leg::Original;
        img_main::func_00285100_0x285100(a.ram.data(), &a.ctx, &runtime);
        const auto history = g_ps2xDispatchHistory;
        const auto cost = cycles;
        g_leg = Leg::None;
        cycles = 0;
        g_ps2xDispatchHistory = {};
        g_ps2xDispatchHistory.next = trial & 63;
        Guest g(b.ram.data(), &b.ctx, &runtime);
        CHECK(nativeForecastStep(g) == Result::Done);
        CHECK(cycles == cost);
        CHECK(history.next == g_ps2xDispatchHistory.next && history.wrapped == g_ps2xDispatchHistory.wrapped);
        CHECK(!std::memcmp(history.pcs, g_ps2xDispatchHistory.pcs, sizeof(history.pcs)));
        const auto diff = compareCtx(a.ctx, b.ctx, 0);
        if (diff.any()) std::fprintf(stderr, "registers %s %s\n", diff.result.c_str(), diff.scratch.c_str());
        CHECK(!diff.any());
        CHECK(!std::memcmp(a.ram.data() + p, b.ram.data() + p, 32));
        CHECK(!std::memcmp(a.ram.data() + top - 576, b.ram.data() + top - 576, 608));
        if ((trial & 255) == 0) CHECK(a.ram == b.ram);
        ++trial;
    }

    void compareHelpers(PS2Runtime &runtime)
    {
        Fixture a, b;
        std::mt19937 rng(102);
        for (int i = 0; i < 2048; ++i)
        {
            const float east = i < 9 ? float(i % 3 - 1) : float(int(rng() % 10000) - 5000) / 1000;
            const float south = i < 9 ? float(i / 3 - 1) : float(int(rng() % 10000) - 5000) / 1000;
            const auto arg = std::bit_cast<float>(uint32_t(rng()));
            for (auto *f : {&a, &b})
            {
                f->airborne(-100, 0, 0, 0, east, south);
                f->ram[0x5A24AC] = uint8_t(i);
                f->ctx.f[12] = arg;
                std::memset(f->ram.data() + top - 16, 0xA5, 16);
            }
            for (const auto pc : {0x2953D0, 0x295540, 0x1CD9E0})
            {
                auto *child = forecastHelper(pc);
                a.ctx.pc = b.ctx.pc = pc;
                cycles = 0;
                g_ps2xDispatchHistory = {};
                g_leg = Leg::Original;
                g_entries[child->slot].orig(a.ram.data(), &a.ctx, &runtime);
                g_leg = Leg::None;
                const auto cost = cycles;
                const auto history = g_ps2xDispatchHistory;
                cycles = 0;
                g_ps2xDispatchHistory = {};
                Guest g(b.ram.data(), &b.ctx, &runtime);
                CHECK(child->run(g) == Result::Done);
                const auto diff = compareCtx(a.ctx, b.ctx, 0);
                if (diff.any()) std::fprintf(stderr, "%X input %d registers %s %s\n",
                                             pc, i, diff.result.c_str(), diff.scratch.c_str());
                CHECK(!diff.any());
                CHECK(cycles == cost);
                CHECK(history.next == g_ps2xDispatchHistory.next);
                CHECK(!std::memcmp(history.pcs, g_ps2xDispatchHistory.pcs, sizeof(history.pcs)));
                CHECK(!std::memcmp(a.ram.data() + top - 16, b.ram.data() + top - 16, 16));
            }
        }
        CHECK(a.ram == b.ram);
        std::puts("6144 standalone wind and square root comparisons passed");
    }

    void boundaries()
    {
        Fixture f;
        f.setup(1024, 1024, 1, 200, 4551266, 0);
        deadline = cycles + 376;
        f.reject();
        deadline = 0;
        pending = true;
        f.reject();
        pending = false;
        f.ram[gp - 21936] = 1;
        f.reject();
        f.ram[gp - 21936] = 0;
        for (auto pc : {0xBBB990, 0xBBB9C0, 0x2DCA30})
        {
            const auto saved = entry(pc);
            entry(pc) = nullptr;
            f.reject();
            entry(pc) = saved;
        }
        SET_GPR_U64(&f.ctx, 6, p); // spin aliases speed
        f.reject();
        SET_GPR_U64(&f.ctx, 6, p + 4);
        SET_GPR_U64(&f.ctx, 4, 0); // live tick
        f.reject();
        SET_GPR_U64(&f.ctx, 4, 1);
        SET_GPR_U64(&f.ctx, 29, PS2_RAM_SIZE - 16);
        f.reject();
        SET_GPR_U64(&f.ctx, 29, top);
        f.airborne(-29, 240, 1, 0, 0, 0);
        f.reject(); // bounce within a quarter tick
        f.airborne(-100, 0, 4, 1, -1, 2);
        deadline = cycles + 12 * 32 + 9 * 8;
        f.reject();
        deadline = 0;
        for (auto pc : {0x1CD9E0, 0x2953D0, 0x295540, 0x1CD6B0})
        {
            const auto saved = entry(pc);
            entry(pc) = nullptr;
            f.reject();
            entry(pc) = saved;
        }
        f.airborne(-100, 0, 0, 0, 1, 0);
        guestWrite(f.ram.data(), 0x3D2880, 0u);
        f.reject(); // modified bearing jump table
    }
}

int main()
{
    auto runtime = std::make_unique<PS2Runtime>();
    g_ps2xCheckpointFast = {&cycles, &end, &deadline, &pending, &stop, end, 0, true, false};
    g_ps2xGifStatFastSlot = &gif;
    bindChild(nativeClock(0x2DCA30), img_main::func_002dca30_0x2dca30);
    bindChild(nativeMatch(0xBBB990), img_game::func_00bbb990_0xbbb990);
    bindChild(nativeMatch(0xBBB9C0), img_game::func_00bbb9c0_0xbbb9c0);
    bindChild(nativeMatch(0x1CD6B0), img_main::func_001cd6b0_0x1cd6b0);
    bindChild(forecastHelper(0x1CD9E0), img_main::func_001cd9e0_0x1cd9e0);
    bindChild(forecastHelper(0x2953D0), img_main::func_002953d0_0x2953d0);
    bindChild(forecastHelper(0x295540), img_main::func_00295540_0x295540);
    boundaries();
    compareHelpers(*runtime);
    Fixture a, b;
    std::mt19937 rng(101);
    for (int speed : {INT32_MIN, -100, 0, 19, 20, 21, 255, 256, 275, 276, 277, 16384, 16385,
                      22528, 22548, 22549, 31000, 64000, INT32_MAX})
        for (float dt : {0.0f, 0.5f, 1.0f, 1.2f})
            for (float resistance : {0.0f, 2.0f, 60.0f, 1.0e12f})
                for (float divisor : {0.0f, 4551266.0f})
                {
                    const uint16_t heading = rng();
                    for (auto *f : {&a, &b}) f->setup(speed, speed, dt, resistance, divisor, heading);
                    compare(a, b, *runtime);
                }
    for (int i = 0; i < 10000; ++i)
    {
        const int speed = int(rng() % 60000), spin = int(rng() % 65536) - 32768;
        const float resistance = float(rng() % 300) / 3, dt = float(rng() % 300) / 100;
        const uint16_t heading = rng();
        for (auto *f : {&a, &b}) f->setup(speed, spin, dt, resistance, 4551266, heading);
        compare(a, b, *runtime);
    }
    for (int i = 0; i < 10000; ++i)
    {
        const int speed = int(rng() % 48000), spin = int(rng() % 65536) - 32768;
        const float dt = float(rng() % 300) / 100;
        const uint16_t heading = rng();
        const int dir = i % 9;
        for (auto *f : {&a, &b})
        {
            f->setup(speed, spin, dt, 60, 4551266, heading);
            f->airborne(i % 4 == 0 ? -64 : -460, i % 4 == 0 ? 0 : float(i - 5000),
                        i % 5 == 0 ? 0 : uint16_t(i), i & 1, float(dir % 3 - 1), float(dir / 3 - 1));
        }
        compare(a, b, *runtime);
    }
    // Cover the speed and altitude thresholds, unsigned turn conversion,
    // low-word overflow, zero divisors and the two wind bearings at the axes.
    for (int speed : {INT32_MIN, -1, 0, 22528, 22529, 46341, INT32_MAX})
        for (float y : {-28.0f, -64.0f, -64.125f})
            for (float dt : {-0.0f, 0.25f, 1.0f, 32.0f})
                for (int zero = 0; zero < 8; ++zero)
                {
                    for (auto *f : {&a, &b})
                    {
                        f->setup(speed, INT32_MAX, dt, 60, (zero & 1) ? 0 : 4551266, 65535);
                        f->airborne(y, 0, (zero & 1) ? 65535 : 1, zero & 1, 0, (zero & 2) ? 1 : -1);
                        if (zero & 2) f->ram[0x591BE4] = 0;
                        if (zero & 4) guestWrite(f->ram.data(), 0x591C00, 0.0f);
                    }
                    compare(a, b, *runtime);
                }
    CHECK(a.ram == b.ram);
    std::printf("%d forecasts identical to translated code, rejection checks passed\n", trial);
}
