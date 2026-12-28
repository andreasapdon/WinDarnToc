#include "WhiteBalance.h"

#include <algorithm>
#include <cmath>

namespace {
using Matrix = WhiteBalance::Matrix;
using Vec3 = std::array<double, 3>;
using Vec2 = std::array<double, 2>;

Matrix multiply(const Matrix &a, const Matrix &b)
{
    Matrix out{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 3; k++)
                out[r][c] += a[r][k] * b[k][c];
    return out;
}

Vec3 multiply(const Matrix &m, const Vec3 &v)
{
    Vec3 out{};
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++)
            out[r] += m[r][k] * v[k];
    return out;
}

Matrix diagonal(const Vec3 &v) { return {{{v[0], 0, 0}, {0, v[1], 0}, {0, 0, v[2]}}}; }

Matrix inverse(const Matrix &m)
{
    Matrix out{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)   // cofactors, transposed
            out[c][r] = m[(r + 1) % 3][(c + 1) % 3] * m[(r + 2) % 3][(c + 2) % 3]
                      - m[(r + 1) % 3][(c + 2) % 3] * m[(r + 2) % 3][(c + 1) % 3];
    const double determinant = m[0][0] * out[0][0] + m[0][1] * out[1][0] + m[0][2] * out[2][0];
    for (auto &row : out)
        for (double &v : row)
            v /= determinant;
    return out;
}

Vec3 xyz(const Vec2 &xy) { return {xy[0] / xy[1], 1, (1 - xy[0] - xy[1]) / xy[1]}; }

Matrix toXYZ(WhiteBalance::Primaries primaries)
{
    const bool wide = primaries == WhiteBalance::Primaries::Rec2020;
    const Vec3 r = xyz(wide ? Vec2{0.708, 0.292} : Vec2{0.64, 0.33});
    const Vec3 g = xyz(wide ? Vec2{0.170, 0.797} : Vec2{0.30, 0.60});
    const Vec3 b = xyz(wide ? Vec2{0.131, 0.046} : Vec2{0.15, 0.06});
    const Matrix m{{{r[0], g[0], b[0]}, {r[1], g[1], b[1]}, {r[2], g[2], b[2]}}};
    return multiply(m, diagonal(multiply(inverse(m), xyz({0.3127, 0.3290}))));
}

/// Black body colour in CIE 1960 uv (Kang et al. 2002, 1667 to 25000 K).
Vec2 blackBody(double mired)
{
    const double m = std::clamp(mired, 40.0, 599.0) / 1000;   // = 1000 / T
    const double x = m > 0.25 ? ((-0.2661239 * m - 0.2343589) * m + 0.8776956) * m + 0.179910
                              : ((-3.0258469 * m + 2.1070379) * m + 0.2226347) * m + 0.240390;
    const double y = m > 1 / 2.222 ? ((-1.1063814 * x - 1.34811020) * x + 2.18555832) * x - 0.20219683
                     : m > 0.25    ? ((-0.9549476 * x - 1.37418593) * x + 2.09137015) * x - 0.16748867
                                   : ((3.0817580 * x - 5.87338670) * x + 3.75112997) * x - 0.37001483;
    const double d = -2 * x + 12 * y + 3;
    return {4 * x / d, 6 * y / d};
}

/// The white of a black body at this temperature, moved `duv` towards green.
Vec3 white(double mired, double duv)
{
    const Vec2 here = blackBody(mired), before = blackBody(mired - 1), after = blackBody(mired + 1);
    const double du = after[0] - before[0], dv = after[1] - before[1], length = std::hypot(du, dv);
    Vec2 normal{-dv / length, du / length};
    if (normal[1] < 0)
        normal = {-normal[0], -normal[1]};   // green is up in the uv diagram
    const double u = here[0] + normal[0] * duv, v = here[1] + normal[1] * duv;
    const double d = 2 * u - 8 * v + 4;
    return xyz({3 * u / d, 2 * v / d});
}
} // namespace

float WhiteBalance::kelvinFrom(float shot) const
{
    const float mired = std::max(1e6f / std::max(shot, 1.0f) - warmth, 1e6f / kMaxKelvin);
    return std::max(1e6f / mired, kMinKelvin);
}

WhiteBalance::Matrix WhiteBalance::matrix(Primaries primaries) const
{
    if (isNone())
        return diagonal({1, 1, 1});
    const Matrix bradford{{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};
    const double base = 1e6 / 4500;
    const Vec3 from = multiply(bradford, white(base - double(warmth), double(tint) / 3000));
    const Vec3 to = multiply(bradford, white(base, 0));
    const Matrix adapt = multiply(inverse(bradford),
                                  multiply(diagonal({to[0] / from[0], to[1] / from[1], to[2] / from[2]}), bradford));
    const Matrix rgb = toXYZ(primaries);
    return multiply(inverse(rgb), multiply(adapt, rgb));
}
