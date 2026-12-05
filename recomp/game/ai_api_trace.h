// The AI API's memory-access trace (docs/AI_API.md §3), for a private build only: force-included (-include) into the
// generated game code, it redefines the READ/WRITE macros of ps2_runtime_macros.h so that every guest load and store
// in the watched RAM (a bitmap of 256-byte blocks, PES6_AIAPI=reads) is counted per guest instruction (ctx->pc, which the generated code sets before each one), with
// the decision-layer call it happens in (ai_api.cpp). Not used by the normal build.
#pragma once
#include "ps2_runtime_macros.h"

#include <cstdint>

namespace pes6::aiapi
{
    extern uint8_t g_traceBlocks[(32u << 20) / 256u / 8u];
    void traceAccess(uint32_t pc, uint32_t addr, uint32_t size, bool store);
    inline bool traceWatched(uint32_t a)
    {
        a &= 0x01FFFFFFu;
        return (g_traceBlocks[a >> 11] >> ((a >> 8) & 7u)) & 1u;
    }
}

#define PES6_AIAPI_TRACE(addr, size, store)                                                                            \
    do                                                                                                                 \
    {                                                                                                                  \
        const uint32_t _ta = (uint32_t)(addr);                                                                         \
        if ((_ta & 0xFE000000u) == 0u && ::pes6::aiapi::traceWatched(_ta))                                             \
            ::pes6::aiapi::traceAccess(ctx->pc, _ta, (size), (store));                                                                                                              \
    } while (0)

#undef READ8
#undef READ16
#undef READ32
#undef READ64
#undef READ128
#undef WRITE8
#undef WRITE16
#undef WRITE32
#undef WRITE64
#undef WRITE128
#define PES6_AIAPI_READ(bits, type, load, fast, addr_)                                                                        \
    ([&]() -> type {                                                                                                   \
        uint32_t _addr = (uint32_t)(addr_);                                                                            \
        PES6_AIAPI_TRACE(_addr, bits / 8, false);                                                                      \
        return PS2Runtime::isSpecialAddress(_addr) ? runtime->load(rdram, ctx, _addr) : fast(_addr);                    \
    }())
#define READ8(addr_) PES6_AIAPI_READ(8, uint8_t, Load8, FAST_READ8, addr_)
#define READ16(addr_) PES6_AIAPI_READ(16, uint16_t, Load16, FAST_READ16, addr_)
#define READ32(addr_) PES6_AIAPI_READ(32, uint32_t, Load32, FAST_READ32, addr_)
#define READ64(addr_) PES6_AIAPI_READ(64, uint64_t, Load64, FAST_READ64, addr_)
#define READ128(addr_) PES6_AIAPI_READ(128, __m128i, Load128, FAST_READ128, addr_)
#define PES6_AIAPI_WRITE(bits, store, fast, addr, val)                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        uint32_t _addr = (addr);                                                                                       \
        PES6_AIAPI_TRACE(_addr, bits / 8, true);                                                                       \
        if (PS2Runtime::isSpecialAddress(_addr))                                                                       \
            runtime->store(rdram, ctx, _addr, (val));                                                                  \
        else                                                                                                           \
            fast(_addr, (val));                                                                                        \
    } while (0)
#define WRITE8(addr, val) PES6_AIAPI_WRITE(8, Store8, FAST_WRITE8, addr, val)
#define WRITE16(addr, val) PES6_AIAPI_WRITE(16, Store16, FAST_WRITE16, addr, val)
#define WRITE32(addr, val) PES6_AIAPI_WRITE(32, Store32, FAST_WRITE32, addr, val)
#define WRITE64(addr, val) PES6_AIAPI_WRITE(64, Store64, FAST_WRITE64, addr, val)
#define WRITE128(addr, val) PES6_AIAPI_WRITE(128, Store128, FAST_WRITE128, addr, val)
