// Standalone microbenchmark. Link in place of harness/main.cpp and rewrite.cpp
// to use the real registry, Guest methods and both separately compiled entries.
#include "../recomp/game/rewrite.cpp"
#include "../recomp/game/game_types.h"

namespace
{
    using namespace pes6::rewrite;
    using namespace pes6::game;
    constexpr uint32_t top = 0x1FE0000;
    constexpr int players = 22;
    constexpr int calls = players * 100000;
    constexpr int rounds = 15;

    void require(bool ok)
    {
        if (!ok) std::abort();
    }

    struct Fixture
    {
        std::vector<uint8_t> ram = std::vector<uint8_t>(PS2_RAM_SIZE);
        R5900Context ctx{};
        uint32_t actors[players]{};

        Fixture()
        {
            for (int i = 0; i != players; ++i)
            {
                const uint32_t player = kMatchPlayers + (i + 1) * kMatchPlayerSize;
                actors[i] = player;
                const uint32_t object = 0x58DA30 + (i + 1) * 128;
                const uint32_t team = i / 11, slot = i % 11;
                const uint32_t row = 0x592980 + 0x348 * (32 * team + slot);
                guestWrite(ram.data(), player + offsetof(MatchPlayer, info), object);
                ram[player + offsetof(MatchPlayer, team)] = team;
                ram[player + offsetof(MatchPlayer, slot)] = slot;
                ram[object + 44] = i != 0;
                ram[row + 0xD4] = i != 1;
                ram[row + 0xF8] = i == 2;
                ram[row + 0x14] = i == 3;
            }
            SET_GPR_S32(&ctx, 29, top);
            SET_GPR_U64(&ctx, 31, 0x123450);
            for (int i : {2, 3, 4, 5, 16, 17})
                std::memset(&ctx.r[i], 11 * i, sizeof(ctx.r[i]));
        }

        // All timed iterations include argument setup and result consumption.
        // Neither implementation can see through this indirect call.
        [[gnu::noinline]] double measure(RewriteFn fn)
        {
            uint32_t sum = 0;
            const auto start = std::chrono::steady_clock::now();
            for (int n = 0; n < calls / players; ++n)
                for (auto player : actors)
                {
                    SET_GPR_S32(&ctx, 4, player);
                    Guest g(ram.data(), &ctx, nullptr);
                    require(fn(g) == Result::Done);
                    sum += GPR_U32((&ctx), 2);
                }
            const auto elapsed = std::chrono::steady_clock::now() - start;
            require(sum == (players - 4) * calls / players);
            return std::chrono::duration<double, std::nano>(elapsed).count() / calls;
        }
    };
}

int main()
{
    addLogic1Rewrites();
    RewriteFn previous = nullptr;
    for (const auto &r : registry())
        if (r.addr == 0xBDB730) previous = r.run;
    require(previous != nullptr);
    Fixture a, b;
    for (auto player : a.actors)
    {
        SET_GPR_S32(&a.ctx, 4, player);
        SET_GPR_S32(&b.ctx, 4, player);
        Guest old(a.ram.data(), &a.ctx, nullptr), test(b.ram.data(), &b.ctx, nullptr);
        require(previous(old) == Result::Done && nativeRoster(test) == Result::Done);
        require(!std::memcmp(a.ctx.r, b.ctx.r, sizeof(a.ctx.r)) && a.ctx.pc == b.ctx.pc);
        require(a.ram == b.ram);
    }
    b.ram[0x591C09] = 5;
    Guest special(b.ram.data(), &b.ctx, nullptr);
    SET_GPR_S32(&b.ctx, 4, b.actors[4]);
    const auto saved = b.ctx;
    require(nativeRoster(special) == Result::Declined);
    require(!std::memcmp(saved.r, b.ctx.r, sizeof(saved.r)));
    b.ram[0x591C09] = 0;
    require(a.ram == b.ram);
    a.measure(previous);
    a.measure(nativeRoster);
    double old[rounds], test[rounds];
    for (int i = 0; i < rounds; ++i)
    {
        if (i % 2 == 0) old[i] = a.measure(previous);
        test[i] = a.measure(nativeRoster);
        if (i % 2 != 0) old[i] = a.measure(previous);
        std::printf("pair %d  %.3f  %.3f ns/call\n", i + 1, old[i], test[i]);
    }
    std::sort(old, old + rounds);
    std::sort(test, test + rounds);
    std::printf("%d calls/batch, median %.3f -> %.3f ns/call\n", calls, old[rounds / 2], test[rounds / 2]);
}
