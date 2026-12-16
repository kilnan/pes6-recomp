// Exercise every possible scheduler stop in the sort at 9741D0 with
// synthetic lists. Use the actual translated entry and deadline path.
// Check the model gates on both sides of the realtime probe and force
// a yield at each of the side-cell wrapper's two calls.
#include "../recomp/game/rewrite.cpp"
#include "../recomp/game/game_types.h"
#include "pes6_images.h"
#include "../work/gen/game/src/game_functions.h"

#include <random>

namespace
{
    using namespace pes6::rewrite;
    using namespace pes6::game;
    constexpr uint32_t player = kMatchPlayers + 12 * kMatchPlayerSize;
    constexpr uint32_t frame = 0x1FE0000, caller = 0x973E94;
    constexpr uint32_t first = 0x9741D0;
    using List = std::array<uint8_t, 22>;
    using Keys = std::array<uint32_t, 23>;

    int trials = 0;
    void require(bool ok, int line)
    {
        if (ok) return;
        std::fprintf(stderr, "budget fixture %d failed at line %d\n", trials, line);
        std::exit(1);
    }
#define CHECK(expr) require((expr), __LINE__)

    struct Fixture
    {
        std::vector<uint8_t> ram = std::vector<uint8_t>(PS2_RAM_SIZE);
        R5900Context start{};

        Fixture()
        {
            for (int i = 1; i < 32; ++i) std::memset(&start.r[i], 7 * i, 16);
            for (int i = 0; i < 32; ++i) start.f[i] = 100 + i;
            start.pc = first;
            SET_GPR_U64(&start, 16, player);
            SET_GPR_U64(&start, 29, frame);
            SET_GPR_U64(&start, 14, 0);
            SET_GPR_U64(&start, 13, player);
            SET_GPR_U64(&start, 6, 255);
            SET_GPR_U64(&start, 10, 10);
            for (int i = 0; i < 128; ++i) ram[frame + i] = uint8_t(i + 11);
            guestWrite(ram.data(), frame + 112, uint64_t(caller));
        }

        void setup(const List &ids, const Keys &d)
        {
            guestWrite(ram.data(), player + 0x158, d);
            guestWrite(ram.data(), player + 0x1B4, ids);
        }
    };

    // The test owns this scheduler. Force its next event without running
    // the rest of the machine. Both branches start with the same clock.
    void resetClock(uint64_t deadline)
    {
        auto &f = g_ps2xCheckpointFast;
        *f.eeCycle = 0;
        f.fastLimit = 1000000;
        const_cast<uint64_t &>(*f.sliceEnd) = f.fastLimit;
        const_cast<std::atomic<uint64_t> *>(f.nextDeadline)->store(deadline);
        const_cast<std::atomic<bool> *>(f.pending)->store(false);
    }

    void modelGates(uint8_t *ram)
    {
        addCullRewrites();
        R5900Context ctx{};
        constexpr uint32_t gp = 0x3EF370, model = 0x600000;
        SET_GPR_U64(&ctx, 28, gp);
        SET_GPR_U64(&ctx, 4, model);
        auto &clock = g_ps2xCheckpointFast;
        int cases = 0;
        for (const auto &r : registry())
        {
            if (r.addr != fn::kModelCull && r.addr != 0x1423D0) continue;
            Entry entry{};
            entry.r = r;
            const auto check = [&](uint32_t upper) {
                resetClock(0);
                clock.realtimeProbe = 0;
                clock.realtime = true;
                entry.modelBudget = false;
                CHECK(!fits(entry, ram, &ctx));
                entry.modelBudget = true;
                CHECK(checkpointBound(entry, ram, &ctx) == upper);
                if (upper < 1024)
                {
                    clock.realtimeProbe = 1023 - upper;
                    CHECK(fits(entry, ram, &ctx));
                    // A cycle deadline still wins even with a spare probe.
                    resetClock(r.cyclesFor(ram, &ctx));
                    CHECK(!fits(entry, ram, &ctx));
                    resetClock(0);
                    ++clock.realtimeProbe;
                }
                CHECK(!fits(entry, ram, &ctx));
                clock.realtime = false;
                clock.realtimeProbe = 0;
                CHECK(fits(entry, ram, &ctx));
                ++cases;
            };
            if (r.addr == fn::kModelCull)
            {
                guestWrite(ram, gp - 23428, uint32_t(0));
                check(10);
                guestWrite(ram, gp - 23428, uint32_t(1));
                for (uint32_t n = 0; n <= 65; ++n)
                {
                    guestWrite(ram, gp - 32572, n);
                    check(n <= 64 ? 3 + 13 * n : r.maxCheckpoints);
                }
            }
            else
            {
                for (uint8_t dirty : {0, 1})
                {
                    guestWrite(ram, kCameraModule + offsetof(CameraModule, dirty), dirty);
                    for (uint32_t n = 0; n <= 1025; ++n)
                    {
                        guestWrite(ram, model + 12, n);
                        check(n <= 1024 ? 14 + 5 * n + 66 * dirty : r.maxCheckpoints);
                    }
                }
            }
        }
        CHECK(cases == 2119);
        std::printf("%d model budget cases passed\n", cases);
    }

    struct Suite
    {
        PS2Runtime &runtime;
        Fixture original, native;
        std::array<int, 5> stops{};

        void callLabels()
        {
            const auto *image = pes6::findByName("game");
            CHECK(image);
            const auto entry = [&](uint32_t pc) {
                for (uint32_t i = 0; i < image->entryCount; ++i)
                    if (image->entries[i].addr == pc) return image->entries[i].fn;
                return PS2Runtime::RecompiledFunction{};
            };
            // Each corrected JAL must resume in the original caller.
            struct Call { uint32_t caller, target, jal; };
            constexpr Call calls[] = {
                {0x940D30, 0x9B3070, 0x941108}, {0x940D30, 0x9B3070, 0x9418A0},
                {0x940D30, 0x9B34C0, 0x941728}, {0xA09230, 0x997EB0, 0xA092FC},
                {0xAA3210, 0x9B33A0, 0xAA329C}, {0xAA3980, 0x207390, 0xAA3B74},
                {0xB863E0, 0xBD3BA0, 0xB865E8}, {0xB863E0, 0xBD3BE0, 0xB865F4},
            };
            for (auto [parent, target, jal] : calls)
            {
                CHECK(entry(parent) && entry(parent) == entry(jal + 8));
                for (uint32_t site : {jal, jal + 4})
                {
                    auto ctx = native.start;
                    ctx.branch_pc = site;
                    resetClock(8);
                    Guest g(native.ram.data(), &ctx, &runtime);
                    CHECK(!g.call(target, site));
                    CHECK(g_ps2xCheckpointFast.pending->load() && *g_ps2xCheckpointFast.eeCycle == 8);
                    CHECK(ctx.pc == target && ctx.branch_pc == jal && g.reg(31) == jal + 8);
                }
            }
            std::puts("Eight call sites and their original return labels passed");
        }

        void sideCell()
        {
            addW14Rewrites();
            RewriteFn run = nullptr;
            for (const auto &r : registry())
                if (r.addr == 0xAA3210) run = r.run;
            CHECK(run);
            // Return from the first child without doing any work. The
            // scheduler can then stop the second dispatch at cycle 16.
            const auto idx = (0x987A80u - g_ps2RecompiledFunctionTableBase) >> 2;
            CHECK(idx < g_ps2RecompiledFunctionTableSlotCount);
            auto &slot = g_ps2RecompiledFunctionTable[idx];
            const auto saved = slot;
            slot = [](uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = GPR_U32(ctx, 31); };
            const auto &clock = g_ps2xCheckpointFast;
            for (int deadline : {8, 16})
            {
                auto a = original.start;
                a.pc = 0xAA3210;
                SET_GPR_U64(&a, 4, player);
                SET_GPR_U64(&a, 31, caller);
                auto b = a;
                resetClock(deadline);
                img_game::func_00aa3210_0xaa3210(original.ram.data(), &a, &runtime);
                CHECK(clock.pending->load() && *clock.eeCycle == deadline);
                CHECK(a.pc == (deadline == 8 ? 0x987A80 : 0x9B33A0));
                CHECK(GPR_U32((&a), 31) == (deadline == 8 ? 0xAA3244 : 0xAA32A4));
                resetClock(deadline);
                Guest g(native.ram.data(), &b, &runtime);
                CHECK(run(g) == Result::Resumed);
                CHECK(clock.pending->load() && *clock.eeCycle == deadline);
                CHECK(!compareCtx(a, b, 0).any() && a.branch_pc == b.branch_pc && !b.in_delay_slot);
                CHECK(original.ram == native.ram);
            }
            slot = saved;
            std::puts("Both side-cell call deadlines matched the translation");
        }

        uint64_t compare(const List &ids, const Keys &d, uint64_t deadline)
        {
            original.setup(ids, d);
            native.setup(ids, d);
            auto a = original.start, b = native.start;
            const auto &clock = g_ps2xCheckpointFast;
            const auto history = g_ps2xDispatchHistory;
            resetClock(deadline);
            img_game::func_00973ec0_0x973ec0(original.ram.data(), &a, &runtime);
            const auto cycles = *clock.eeCycle;
            const bool stopped = clock.pending->load();
            resetClock(deadline);
            Guest g(native.ram.data(), &b, &runtime);
            CHECK(continuePlayerOrder(g) == (stopped ? Result::Resumed : Result::Done));
            CHECK(*clock.eeCycle == cycles && clock.pending->load() == stopped);
            CHECK(history.next == g_ps2xDispatchHistory.next && history.wrapped == g_ps2xDispatchHistory.wrapped);
            CHECK(!std::memcmp(history.pcs, g_ps2xDispatchHistory.pcs, sizeof(history.pcs)));
            const auto diff = compareCtx(a, b, 0);
            if (diff.any()) std::fprintf(stderr, "%X vs %X, registers %s %s\n", a.pc, b.pc,
                                         diff.result.c_str(), diff.scratch.c_str());
            CHECK(!diff.any() && a.branch_pc == b.branch_pc && !b.in_delay_slot);
            CHECK(!std::memcmp(original.ram.data() + player, native.ram.data() + player, kMatchPlayerSize));
            CHECK(!std::memcmp(original.ram.data() + frame, native.ram.data() + frame, 128));
            if ((trials++ & 255) == 0) CHECK(original.ram == native.ram);
            constexpr uint32_t exits[] = {0x974220, 0x9741E8, 0x9741D8, 0x9741D0, caller};
            const auto exit = std::find(std::begin(exits), std::end(exits), a.pc);
            CHECK(exit != std::end(exits) && (stopped == (a.pc != caller)));
            ++stops[exit - exits];
            return cycles;
        }

        void sweep(const List &ids, const Keys &d)
        {
            const auto cost = compare(ids, d, 0);
            for (uint64_t t = 32; t <= cost; t += 32)
                CHECK(compare(ids, d, t) == t);
            CHECK(compare(ids, d, cost + 1) == cost);
        }

        void reject(const List &ids, const Keys &d)
        {
            native.setup(ids, d);
            auto ctx = native.start;
            const auto before = native.ram;
            resetClock(0);
            Guest g(native.ram.data(), &ctx, &runtime);
            CHECK(continuePlayerOrder(g) == Result::Declined);
            CHECK(!compareCtx(native.start, ctx, 0).any() && before == native.ram);
            CHECK(*g_ps2xCheckpointFast.eeCycle == 0);
        }
    };
}

int main()
{
    auto runtime = std::make_unique<PS2Runtime>();
    Suite suite{*runtime};
    runtime->eeScheduler().reset(suite.original.ram.data(), suite.original.start);
    uint32_t gif = 0;
    g_ps2xGifStatFastSlot = &gif;
    CHECK(g_ps2xCheckpointFast.leaf && !g_ps2xCheckpointFast.realtime);
    List ids;
    Keys d{};
    for (unsigned i = 0; i < ids.size(); ++i)
    {
        ids[i] = i + 1;
        d[i + 1] = UINT32_MAX - i;
    }
    suite.sweep(ids, d); // every pair swaps, including the last pair on both sides
    d.fill(0x80000000u);
    suite.sweep(ids, d); // every pair ties
    std::mt19937 rng(973);
    for (int count = 0; count <= 11; ++count)
    {
        for (auto &key : d) key = rng();
        for (int i = 0; i < 11; ++i)
        {
            ids[i] = i < count ? i + 1 : 255;
            ids[i + 11] = i < 11 - count ? i + 12 : 255;
        }
        suite.sweep(ids, d);
    }
    ids.fill(255);
    suite.sweep(ids, d);
    for (int n = 0; n < 4096; ++n)
    {
        for (auto &key : d) key = rng();
        for (unsigned side : {0u, 11u})
        {
            const auto size = rng() % 12;
            for (unsigned i = 0; i < 11; ++i) ids[side + i] = i < size ? side + i + 1 : 255;
            std::shuffle(ids.begin() + side, ids.begin() + side + size, rng);
        }
        suite.compare(ids, d, rng() % 6800);
    }
    CHECK(suite.original.ram == suite.native.ram);
    suite.callLabels();
    suite.sideCell();
    ids.fill(255);
    ids[0] = 23; // would alias the list itself
    suite.reject(ids, d);
    ids[0] = 255;
    ids[1] = 11;
    suite.reject(ids, d);
    for (int count : suite.stops) CHECK(count > 0);
    modelGates(suite.original.ram.data());
    const auto &s = suite.stops;
    std::printf("%d orders identical, swap %d, pair %d, pass %d, team %d, done %d, two rejections passed\n",
                trials, s[0], s[1], s[2], s[3], s[4]);
}
