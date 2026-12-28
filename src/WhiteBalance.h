#pragma once

// Temperature and tint for the preview, as a change from how the clip was shot. Port of the Mac WhiteBalance.

#include <array>

struct WhiteBalance
{
    using Matrix = std::array<std::array<double, 3>, 3>;   // rows

    /// In mireds (a million divided by the colour temperature), in which a step looks about the same size
    /// at any temperature. Positive is warmer.
    float warmth = 0;
    /// Positive is more magenta, negative greener.
    float tint = 0;

    static constexpr int kMaxWarmth = 150;
    static constexpr int kMaxTint = 50;
    static constexpr float kMinKelvin = 2000;
    static constexpr float kMaxKelvin = 50000;

    bool isNone() const { return warmth == 0 && tint == 0; }
    bool operator==(const WhiteBalance &o) const { return warmth == o.warmth && tint == o.tint; }
    bool operator!=(const WhiteBalance &o) const { return !(*this == o); }

    /// The camera setting this amounts to for a clip shot at `shot` kelvin, within what the SDK allows.
    float kelvinFrom(float shot) const;

    /// For ProRes, which has no white balance of its own to change. Multiplies linear RGB. The clip's real
    /// temperature isn't known, so the change is measured from a middling one, 4500 K: an approximation of
    /// what the camera would have done, close enough to view by.
    enum class Primaries { Rec709, Rec2020 };
    Matrix matrix(Primaries primaries) const;
};
