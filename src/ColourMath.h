#pragma once

// Small matrices and white points, for white balance and for developing CinemaDNG.

#include <algorithm>
#include <array>
#include <cmath>

namespace ColourMath {

using V2 = std::array<double, 2>;
using V3 = std::array<double, 3>;
using M3 = std::array<V3, 3>;   // rows

inline M3 multiply(const M3 &a, const M3 &b)
{
    M3 out{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 3; k++)
                out[r][c] += a[r][k] * b[k][c];
    return out;
}

inline V3 multiply(const M3 &m, const V3 &v)
{
    V3 out{};
    for (int r = 0; r < 3; r++)
        out[r] = m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2];
    return out;
}

inline M3 diagonal(const V3 &d) { return {V3{d[0], 0, 0}, V3{0, d[1], 0}, V3{0, 0, d[2]}}; }

inline double determinant(const M3 &m)
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
         + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

inline M3 inverse(const M3 &m)
{
    const auto cofactor = [&m](int r, int c) {
        const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
        return m[r1][c1] * m[r2][c2] - m[r1][c2] * m[r2][c1];
    };
    const double det = determinant(m);
    M3 out{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            out[r][c] = cofactor(c, r) / det;
    return out;
}

inline V3 xyz(const V2 &xy) { return {xy[0] / xy[1], 1, (1 - xy[0] - xy[1]) / xy[1]}; }

/// Linear RGB with these primaries and a D65 white, to XYZ.
inline M3 rgbToXyz(const V2 &red, const V2 &green, const V2 &blue)
{
    const V3 r = xyz(red), g = xyz(green), b = xyz(blue);
    const M3 m{V3{r[0], g[0], b[0]}, V3{r[1], g[1], b[1]}, V3{r[2], g[2], b[2]}};
    return multiply(m, diagonal(multiply(inverse(m), xyz({0.3127, 0.3290}))));
}

inline M3 rec709ToXyz() { return rgbToXyz({0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}); }
inline M3 rec2020ToXyz() { return rgbToXyz({0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}); }

/// Makes what's white under `from` white under `to` (Bradford). Both are XYZ.
inline M3 adaptation(const V3 &from, const V3 &to)
{
    const M3 bradford{V3{0.8951, 0.2664, -0.1614}, V3{-0.7502, 1.7135, 0.0367}, V3{0.0389, -0.0685, 1.0296}};
    const V3 a = multiply(bradford, from), b = multiply(bradford, to);
    return multiply(inverse(bradford), multiply(diagonal({b[0] / a[0], b[1] / a[1], b[2] / a[2]}), bradford));
}

constexpr double kMinMired = 40, kMaxMired = 599;

/// Black body colour in CIE 1960 uv (Kang et al. 2002, 1667 to 25000 K).
inline V2 blackBody(double mired)
{
    const double m = std::clamp(mired, kMinMired, kMaxMired) / 1000;   // = 1000 / T
    const double x = m > 0.25 ? ((-0.2661239 * m - 0.2343589) * m + 0.8776956) * m + 0.179910
                              : ((-3.0258469 * m + 2.1070379) * m + 0.2226347) * m + 0.240390;
    const double y = m > 1 / 2.222 ? ((-1.1063814 * x - 1.34811020) * x + 2.18555832) * x - 0.20219683
                   : m > 0.25      ? ((-0.9549476 * x - 1.37418593) * x + 2.09137015) * x - 0.16748867
                                   : ((3.0817580 * x - 5.87338670) * x + 3.75112997) * x - 0.37001483;
    const double d = -2 * x + 12 * y + 3;
    return {4 * x / d, 6 * y / d};
}

/// The direction across the black body line at this temperature, towards green.
inline V2 towardsGreen(double mired)
{
    const double m = std::clamp(mired, kMinMired + 1, kMaxMired - 1);
    const V2 after = blackBody(m + 1), before = blackBody(m - 1);
    const double du = after[0] - before[0], dv = after[1] - before[1], length = std::hypot(du, dv);
    V2 normal{-dv / length, du / length};
    if (normal[1] < 0)   // green is up in the uv diagram
        normal = {-normal[0], -normal[1]};
    return normal;
}

/// The white of a black body at this temperature, moved `duv` towards green.
inline V3 white(double mired, double duv)
{
    const V2 here = blackBody(mired), normal = towardsGreen(mired);
    const double u = here[0] + normal[0] * duv, v = here[1] + normal[1] * duv;
    const double d = 2 * u - 8 * v + 4;
    return xyz({3 * u / d, 2 * v / d});
}

/// The other way round: the temperature (in mireds) nearest to a white, and how far that is towards green.
struct Temperature { double mired = 0, duv = 0; };
inline Temperature temperatureOf(const V2 &xy)
{
    const double d = -2 * xy[0] + 12 * xy[1] + 3, u = 4 * xy[0] / d, v = 6 * xy[1] / d;
    double best = kMinMired, nearest = 1e9;
    const auto search = [&](double from, double to, double step) {
        for (double m = std::max(from, kMinMired); m <= std::min(to, kMaxMired); m += step) {
            const V2 b = blackBody(m);
            const double distance = std::hypot(u - b[0], v - b[1]);
            if (distance < nearest) {
                nearest = distance;
                best = m;
            }
        }
    };
    search(kMinMired, kMaxMired, 8);
    for (double step : {1.0, 0.1, 0.01})
        search(best - step * 10, best + step * 10, step);
    const V2 b = blackBody(best), normal = towardsGreen(best);
    return {best, (u - b[0]) * normal[0] + (v - b[1]) * normal[1]};
}

} // namespace ColourMath
