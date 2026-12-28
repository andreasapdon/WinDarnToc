#include "WhiteBalance.h"

#include <algorithm>
#include <cmath>

namespace {
using V2 = std::array<double, 2>;
using V3 = std::array<double, 3>;
using M3 = std::array<V3, 3>;   // rows

M3 multiply(const M3 &a, const M3 &b)
{
    M3 out{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 3; k++)
                out[r][c] += a[r][k] * b[k][c];
    return out;
}

V3 multiply(const M3 &m, const V3 &v)
{
    V3 out{};
    for (int r = 0; r < 3; r++)
        out[r] = m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2];
    return out;
}

M3 diagonal(const V3 &d) { return {V3{d[0], 0, 0}, V3{0, d[1], 0}, V3{0, 0, d[2]}}; }

M3 inverse(const M3 &m)
{
    const auto cofactor = [&m](int r, int c) {
        const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
        return m[r1][c1] * m[r2][c2] - m[r1][c2] * m[r2][c1];
    };
    const double det = m[0][0] * cofactor(0, 0) + m[0][1] * cofactor(0, 1) + m[0][2] * cofactor(0, 2);
    M3 out{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            out[r][c] = cofactor(c, r) / det;
    return out;
}

V3 xyz(const V2 &xy) { return {xy[0] / xy[1], 1, (1 - xy[0] - xy[1]) / xy[1]}; }

M3 rgbToXyz(WhiteBalance::Primaries primaries)
{
    const bool wide = primaries == WhiteBalance::Primaries::Rec2020;
    const V3 r = xyz(wide ? V2{0.708, 0.292} : V2{0.64, 0.33});
    const V3 g = xyz(wide ? V2{0.170, 0.797} : V2{0.30, 0.60});
    const V3 b = xyz(wide ? V2{0.131, 0.046} : V2{0.15, 0.06});
    const M3 m{V3{r[0], g[0], b[0]}, V3{r[1], g[1], b[1]}, V3{r[2], g[2], b[2]}};
    return multiply(m, diagonal(multiply(inverse(m), xyz({0.3127, 0.3290}))));
}

/// Black body colour in CIE 1960 uv (Kang et al. 2002, 1667 to 25000 K).
V2 blackBody(double mired)
{
    const double m = std::clamp(mired, 40.0, 599.0) / 1000;   // = 1000 / T
    const double x = m > 0.25 ? ((-0.2661239 * m - 0.2343589) * m + 0.8776956) * m + 0.179910
                              : ((-3.0258469 * m + 2.1070379) * m + 0.2226347) * m + 0.240390;
    const double y = m > 1 / 2.222 ? ((-1.1063814 * x - 1.34811020) * x + 2.18555832) * x - 0.20219683
                   : m > 0.25      ? ((-0.9549476 * x - 1.37418593) * x + 2.09137015) * x - 0.16748867
                                   : ((3.0817580 * x - 5.87338670) * x + 3.75112997) * x - 0.37001483;
    const double d = -2 * x + 12 * y + 3;
    return {4 * x / d, 6 * y / d};
}

/// The white of a black body at this temperature, moved `duv` towards green.
V3 white(double mired, double duv)
{
    const V2 here = blackBody(mired), after = blackBody(mired + 1), before = blackBody(mired - 1);
    const double du = after[0] - before[0], dv = after[1] - before[1], length = std::hypot(du, dv);
    V2 normal{-dv / length, du / length};
    if (normal[1] < 0)   // green is up in the uv diagram
        normal = {-normal[0], -normal[1]};
    const double u = here[0] + normal[0] * duv, v = here[1] + normal[1] * duv;
    const double d = 2 * u - 8 * v + 4;
    return xyz({3 * u / d, 2 * v / d});
}
}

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
    const M3 bradford{V3{0.8951, 0.2664, -0.1614}, V3{-0.7502, 1.7135, 0.0367}, V3{0.0389, -0.0685, 1.0296}};
    constexpr double base = 1e6 / 4500;
    const V3 from = multiply(bradford, white(base - warmth, tint / 3000.0));
    const V3 to = multiply(bradford, white(base, 0));
    const M3 adapt = multiply(inverse(bradford), multiply(diagonal({to[0] / from[0], to[1] / from[1], to[2] / from[2]}), bradford));
    const M3 rgb = rgbToXyz(primaries);
    const M3 all = multiply(inverse(rgb), multiply(adapt, rgb));
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            out[r][c] = float(all[r][c]);
    return out;
}
