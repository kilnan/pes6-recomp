// Standalone differential test of --ee-gpr-low against the pinned setters.
#include "pes6_ee_gpr.h"

#include <array>
#include <cstdio>
#include <random>

int main()
{
    std::mt19937_64 random(0x5900);
    constexpr uint64_t edges[] = {0, 1, 0x7fffffffu, 0x80000000u, 0xffffffffu, 0x100000000ull,
                                  0x7fffffffffffffffull, 0x8000000000000000ull, UINT64_MAX};
    R5900Context stock{}, trial{};
    unsigned checks = 0;
    for (unsigned i = 0; i < 2048; ++i)
    {
        const uint64_t value = i < std::size(edges) ? edges[i] : random();
        for (int reg = 0; reg < 32; ++reg)
        {
            for (int op = 0; op < 5; ++op)
            {
                const uint64_t initial[] = {random(), random()};
                std::memcpy(&stock.r[reg], initial, sizeof(initial));
                std::memcpy(&trial.r[reg], initial, sizeof(initial));
                switch (op)
                {
                case 0:
                    SET_GPR_S32((&stock), reg, value);
                    pes6::ee::setLow<int32_t>(&trial, reg, value);
                    break;
                case 1:
                    SET_GPR_U32((&stock), reg, value);
                    pes6::ee::setLow<int32_t>(&trial, reg, value);
                    break;
                case 2:
                    SET_GPR_ZE32((&stock), reg, value);
                    pes6::ee::setLow<uint32_t>(&trial, reg, value);
                    break;
                case 3:
                    SET_GPR_S64((&stock), reg, value);
                    pes6::ee::setLow<int64_t>(&trial, reg, value);
                    break;
                case 4:
                    SET_GPR_U64((&stock), reg, value);
                    pes6::ee::setLow<int64_t>(&trial, reg, value);
                    break;
                }
                if (std::memcmp(stock.r, trial.r, sizeof(stock.r)))
                {
                    std::fprintf(stderr, "mismatch at sample %u reg %d setter %d\n", i, reg, op);
                    return 1;
                }
                ++checks;
            }
        }
    }
    std::printf("%u GPR comparisons passed\n", checks);
}
