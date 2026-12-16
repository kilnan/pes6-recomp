// Scalar writes in generated EE code (postprocess.py --ee-gpr-low).
#pragma once
#include "ps2_runtime_macros.h"

#include <bit>
#include <cstdint>
#include <cstring>

namespace pes6::ee
{
    // Match the stock setter's conversion before widening to 64 bits. In
    // particular, both S32 and U32 sign-extend. Only ZE32 zero-extends.
    template<class Narrow, class Value>
    inline void setLow(R5900Context *ctx, int reg, Value value)
    {
        if (reg == 0)
            return;
        const int64_t low = static_cast<int64_t>(static_cast<Narrow>(value));
        if constexpr (std::endian::native == std::endian::little)
        {
            // The first eight bytes are lane 0. Leave the high lane in place
            // even when a later vector instruction reads the entire register.
            std::memcpy(&ctx->r[reg], &low, sizeof(low));
        }
        else
        {
            SET_GPR_S64(ctx, reg, low);
        }
    }
}
