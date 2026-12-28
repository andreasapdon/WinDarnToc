#pragma once

// A 3D LUT read from a .cube file, and the per-pixel work that shows a ProRes frame through it.
// Port of the Mac LUTCube.

#include <QImage>
#include <QString>

#include <array>
#include <functional>
#include <memory>
#include <vector>

/// size³ RGB entries, red changing fastest, input 0…1.
struct LutCube
{
    using Rgb = std::array<float, 3>;

    static constexpr int kMaxSize = 128;
    static constexpr int kRebuiltSize = 65;   // used when a LUT has to be rebuilt on a new grid

    int size = 0;
    std::vector<float> values;

    /// Reads a .cube file: 3D, 1D, or Resolve's 1D shaper followed by a 3D table. Anything but a plain
    /// 3D table over 0…1 is rebuilt as one. Null, with `error` set, if it can't be read.
    static std::shared_ptr<const LutCube> load(const QString &path, QString *error);

    /// The LUT's output for one colour, interpolated between its entries. Input is held to 0…1.
    Rgb value(const Rgb &rgb) const;

    /// The values as the Blackmagic RAW SDK takes them: blue changing fastest, not red.
    std::vector<float> brawValues() const;
};

/// Mixes the channels in linear light, for white balance.
struct LinearMix
{
    static constexpr int kEncodedSize = 4097;

    std::array<float, 9> matrix{};      // rows; multiplies linear RGB
    float low = 0, high = 1;            // the range of linear light the picture can hold
    /// Linear light back to picture values, spaced evenly in the fourth root, as dark tones need more.
    std::vector<float> encoded;

    LutCube::Rgb apply(const LutCube::Rgb &linear) const;
};

/// Turns a decoded 16-bit frame (Format_RGBA64) into 8 bits for display: each channel goes through
/// `table` (65536 entries), then the colour through `mix` (`table` then has to give linear light) and
/// `lut`, if there are any.
QImage renderPreview(const QImage &source, const std::vector<float> &table, const LinearMix *mix, const LutCube *lut);
