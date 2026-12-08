// Windows build: lroundf/lround from mingw-w64 + UCRT go through the CRT's floating-point environment handling and
// are slow; the software GS rasterizer calls std::lround per colour channel of every bilinear sample
// (gs_cpu_backend.cpp bilinear()). These definitions, linked into the exe, take precedence over the library ones.
// Same result for every value that fits a long: round half away from zero.
#include <cmath>

extern "C" long lroundf(float x)
{
    float t = __builtin_truncf(x);
    if (__builtin_fabsf(x - t) >= 0.5f)
        t += __builtin_copysignf(1.0f, x);
    return static_cast<long>(t);
}

extern "C" long lround(double x)
{
    double t = __builtin_trunc(x);
    if (__builtin_fabs(x - t) >= 0.5)
        t += __builtin_copysign(1.0, x);
    return static_cast<long>(t);
}
