#pragma once

#include <algorithm>

namespace dfx
{
struct BuildMacro
{
    double filter, noise;
    int rate;
    double rollDb, verb, pitch;
};

/** shared/build.ts, before the levers. */
inline BuildMacro buildMacro (double b)
{
    const auto clamp = [] (double x) { return std::clamp (x, 0.0, 1.0); };
    const double pitch = clamp (4 * b - 3);
    return { b, clamp ((b - 0.25) / 0.75), b < 0.02 ? 0 : b < 0.5 ? 1 : b < 0.75 ? 2 : b < 0.875 ? 4 : 8,
             -18 + 18 * b, 0.6 * b * b, 12 * pitch * pitch };
}
} // namespace dfx
