// Optional generated EE loads and stores (postprocess.py --ee-ram).
#pragma once
#include "ps2_runtime_macros.h"

namespace pes6::ee
{
    // Keep the READ lambdas and wrapping copies out of the hot path. At -O1
    // Clang otherwise spills their captures even before the RAM bounds check.
#if __has_cpp_attribute(gnu::noinline)
#define PES6_EE_SLOW [[gnu::noinline]]
#else
#define PES6_EE_SLOW
#endif
    template<class T>
    PES6_EE_SLOW inline T readSlow(uint8_t *rdram, R5900Context *ctx, auto *runtime, uint32_t addr)
    {
        if constexpr (sizeof(T) == 1) return READ8(addr);
        else if constexpr (sizeof(T) == 2) return READ16(addr);
        else if constexpr (sizeof(T) == 4) return READ32(addr);
        else if constexpr (sizeof(T) == 8) return READ64(addr);
        else return READ128(addr);
    }

    template<class T>
    PES6_EE_SLOW inline void writeSlow(uint8_t *rdram, R5900Context *ctx, auto *runtime, uint32_t addr, T value)
    {
        if constexpr (sizeof(T) == 1) WRITE8(addr, value);
        else if constexpr (sizeof(T) == 2) WRITE16(addr, value);
        else if constexpr (sizeof(T) == 4) WRITE32(addr, value);
        else if constexpr (sizeof(T) == 8) WRITE64(addr, value);
        else WRITE128(addr, value);
    }
#undef PES6_EE_SLOW

    // A single unsigned comparison covers both address classification and
    // wraparound. Preserve the stock macros for aliases, MMIO, scratchpad and
    // split accesses, including the fault PC. memcpy permits unaligned data.
    // A nonzero faultPc is allowed only if the next statement overwrites
    // ctx->pc. No RAM access through memcpy can inspect the register file.
    template<class T>
    inline T read(uint8_t *rdram, R5900Context *ctx, auto *runtime, uint32_t addr, uint32_t faultPc = 0)
    {
        if (addr > PS2_RAM_SIZE - sizeof(T)) [[unlikely]]
        {
            if (faultPc) ctx->pc = faultPc;
            return readSlow<T>(rdram, ctx, runtime, addr);
        }
        T value;
        std::memcpy(&value, rdram + addr, sizeof(value));
        return value;
    }

    template<class T>
    inline void write(uint8_t *rdram, R5900Context *ctx, auto *runtime, uint32_t addr, T value, uint32_t faultPc = 0)
    {
        if (addr > PS2_RAM_SIZE - sizeof(T)) [[unlikely]]
        {
            if (faultPc) ctx->pc = faultPc;
            return writeSlow<T>(rdram, ctx, runtime, addr, value);
        }
        // ps2TraceGuestWrite in the pinned runtime is a no-op.
        std::memcpy(rdram + addr, &value, sizeof(value));
    }
}
