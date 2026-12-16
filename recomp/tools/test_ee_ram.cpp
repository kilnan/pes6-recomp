// Standalone differential test for the generated EE RAM helpers.
// No emulator or game data. Use the real address classifier and a mock device.
#include "pes6_ee_ram.h"

#include <array>
#include <cstdio>
#include <random>
#include <vector>

namespace
{
    constexpr uint32_t previous = 0x1110, current = 0x2220;
    struct Fault {};

    struct Device
    {
        uint32_t pc = 0, address = 0;
        unsigned reads = 0, writes = 0;
        bool fault = false;
        std::array<uint8_t, 16> data{};

        void observe(R5900Context *ctx, uint32_t addr)
        {
            pc = ctx->pc;
            address = addr;
            if (fault) throw Fault{};
        }

#define DEVICE_OPS(bits, T)                                                        \
        T Load##bits(uint8_t *, R5900Context *ctx, uint32_t addr)                  \
        {                                                                          \
            ++reads; observe(ctx, addr);                                           \
            T value; std::memcpy(&value, data.data(), sizeof(T)); return value;    \
        }                                                                          \
        void Store##bits(uint8_t *, R5900Context *ctx, uint32_t addr, T value)      \
        {                                                                          \
            ++writes; observe(ctx, addr);                                          \
            std::memcpy(data.data(), &value, sizeof(T));                           \
        }
        DEVICE_OPS(8, uint8_t)
        DEVICE_OPS(16, uint16_t)
        DEVICE_OPS(32, uint32_t)
        DEVICE_OPS(64, uint64_t)
        DEVICE_OPS(128, __m128i)
#undef DEVICE_OPS
    };

    template<class T>
    bool check(uint8_t *ram, uint32_t addr, T value, bool deferred, bool fault)
    {
        R5900Context ctx{};
        Device device{};
        device.fault = fault;
        const bool special = PS2Runtime::isSpecialAddress(addr);
        const uint32_t pc = deferred ? current : 0;
        const uint32_t entry = deferred ? previous : current;
        const uint32_t expected = addr > PS2_RAM_SIZE - sizeof(T) ? current : entry;
        ctx.pc = entry;
        bool threw = false;
        try { pes6::ee::write<T>(ram, &ctx, &device, addr, value, pc); }
        catch (Fault &) { threw = true; }
        if (ctx.pc != expected || threw != fault || device.writes != unsigned(special)) return false;
        if (special && (device.pc != current || device.address != addr)) return false;

        // Independent, byte-wise oracle for mirrors and wraparound.
        uint8_t bytes[sizeof(T)];
        std::memcpy(bytes, &value, sizeof(T));
        for (size_t i = 0; i < sizeof(T); ++i)
        {
            uint8_t &byte = ram[(addr + i) & PS2_RAM_MASK];
            if (byte != (special ? 0 : bytes[i])) return false;
            if (special && device.data[i] != (fault ? 0 : bytes[i])) return false;
        }
        ctx.pc = entry;
        device.pc = 0;
        threw = false;
        try
        {
            T result = pes6::ee::read<T>(ram, &ctx, &device, addr, pc);
            if (std::memcmp(&result, &value, sizeof(T))) return false;
        }
        catch (Fault &) { threw = true; }
        if (ctx.pc != expected || threw != fault || device.reads != unsigned(special)) return false;
        if (special && (device.pc != current || device.address != addr)) return false;
        for (size_t i = 0; i < sizeof(T); ++i) ram[(addr + i) & PS2_RAM_MASK] = 0;
        return true;
    }

    template<class T>
    bool exercise(uint8_t *ram, unsigned &checks)
    {
        std::mt19937 random(0x5900);
        constexpr uint32_t bases[] = {0, PS2_RAM_SIZE, 0x20000000, 0x80000000, 0xa0000000,
                                      PS2_SCRATCHPAD_BASE, PS2_IO_BASE, PS2_GS_PRIV_REG_BASE,
                                      PS2_VU0_DATA_BASE, PS2_BIOS_BASE, 0xc0000000};
        for (uint32_t base : bases)
            for (int delta = -32; delta < 32; ++delta)
                for (bool deferred : {false, true})
                {
                    uint32_t addr = base + delta;
                    T value;
                    uint8_t bytes[sizeof(T)];
                    for (auto &byte : bytes) byte = uint8_t(random());
                    std::memcpy(&value, bytes, sizeof(T));
                    if (!check(ram, addr, value, deferred, false)) return false;
                    ++checks;
                    if (PS2Runtime::isSpecialAddress(addr))
                    {
                        if (!check(ram, addr, value, deferred, true)) return false;
                        ++checks;
                    }
                }
        return true;
    }
}

int main()
{
    std::vector<uint8_t> ram(PS2_RAM_SIZE);
    unsigned checks = 0;
    if (!exercise<uint8_t>(ram.data(), checks) || !exercise<uint16_t>(ram.data(), checks) ||
        !exercise<uint32_t>(ram.data(), checks) || !exercise<uint64_t>(ram.data(), checks) ||
        !exercise<__m128i>(ram.data(), checks))
    {
        std::fprintf(stderr, "RAM mismatch after %u comparisons\n", checks);
        return 1;
    }
    std::printf("%u RAM write/read pairs passed\n", checks);
}
