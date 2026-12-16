// Generated EE scalar arithmetic only (postprocess.py --ee-fpu).
#pragma once
#include "ps2_runtime_macros.h"

namespace pes6::ee
{
    // Match the pinned fast test even for denormal inputs with a normal
    // result. Only bypass the slow helper's first test for exact signed zero
    // with ordinary inputs. Never discard an exponent-255 PS2 operand.
    inline bool hostResult(float a, float b, float r)
    {
        if (ps2_fnormal(r)) [[likely]]
            return true;
        return (std::bit_cast<uint32_t>(r) << 1) == 0 && !(ps2_fspecial(a) | ps2_fspecial(b));
    }

    inline float add(float a, float b)
    {
        const float r = a + b;
        return hostResult(a, b, r) ? r : ps2_fadd_slow(a, b);
    }

    inline float sub(float a, float b)
    {
        const float r = a - b;
        return hostResult(a, b, r) ? r : ps2_fsub_slow(a, b);
    }

    inline float mul(float a, float b)
    {
        const float r = a * b;
        return hostResult(a, b, r) ? r : ps2_fmul_slow(a, b);
    }
}
