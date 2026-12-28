#pragma once

// Temperature and tint for the preview, as a change from how the clip was shot. Port of the Mac WhiteBalance.

#include <array>

/// `warmth` is in mireds (a million divided by the colour temperature), in which a step looks about the
/// same size at any temperature. Positive is warmer. Positive `tint` is more magenta, negative greener.
struct WhiteBalance
{
    float warmth = 0;
    float tint = 0;

    static constexpr int kMaxWarmth = 150;   // either way
    static constexpr int kMaxTint = 50;

    bool isNone() const { return warmth == 0 && tint == 0; }

    /// The camera setting this amounts to for a clip shot at `shot` kelvin, within what the SDK allows.
    float kelvin(float shot) const;

    // ---- For ProRes, which has no white balance of its own to change ----

    enum class Primaries { Rec709, Rec2020 };
    using Matrix = std::array<std::array<float, 3>, 3>;   // rows

    /// Multiplies linear RGB. The clip's real temperature isn't known, so the change is measured from a
    /// middling one, 4500 K: an approximation of what the camera would have done, close enough to view by.
    Matrix matrix(Primaries primaries) const;
};

inline bool operator==(const WhiteBalance &a, const WhiteBalance &b) { return a.warmth == b.warmth && a.tint == b.tint; }
inline bool operator!=(const WhiteBalance &a, const WhiteBalance &b) { return !(a == b); }
