#pragma once

// The clip's sound as a row of peak levels across its whole length, for the strip under the
// filmstrip. Port of the Mac Waveform.swift.

#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

class Clip;

namespace Waveform {
/// Reads the whole clip (blocking: run on a worker thread). Each value is the loudest sample (0…1,
/// any channel) in one equal slice of the clip's video length. `update` gets the peaks so far
/// about every 0.25 s and once at the end, unless `cancelled` is set.
void scan(const std::shared_ptr<Clip> &clip, int bins, const std::shared_ptr<std::atomic<bool>> &cancelled,
          const std::function<void(const QVector<float> &peaks)> &update);

/// Height of a peak (0…1) on a decibel scale from −48 dB, so quiet sound still shows next to a clap.
/// `boost` is the preview's extra volume in dB.
float displayLevel(float peak, float boost = 0);
}
