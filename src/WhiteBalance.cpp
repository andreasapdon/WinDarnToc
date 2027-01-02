#include "WhiteBalance.h"

#include "ColourMath.h"

using namespace ColourMath;

float WhiteBalance::kelvin(float shot) const
{
    constexpr float kMin = 2000, kMax = 50000;
    const float mired = std::max(1e6f / shot - warmth, 1e6f / kMax);
    return std::max(1e6f / mired, kMin);
}

WhiteBalance::Matrix WhiteBalance::matrix(Primaries primaries) const
{
    Matrix out{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    if (isNone())
        return out;
    constexpr double base = 1e6 / 4500;
    const M3 adapt = adaptation(white(base - warmth, tint / 3000.0), white(base, 0));
    const M3 rgb = primaries == Primaries::Rec2020 ? rec2020ToXyz() : rec709ToXyz();
    const M3 all = multiply(inverse(rgb), multiply(adapt, rgb));
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            out[r][c] = float(all[r][c]);
    return out;
}
