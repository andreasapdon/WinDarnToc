#pragma once

// Makes the preview's sound louder or quieter. Volume controls stop at the recorded level, which doesn't
// help a quiet clip, so quiet sound is raised by the full amount and whatever would go over full scale is
// eased down to just below it. The Mac app uses Apple's dynamics processor for this; Windows has no
// equivalent, so this is our own.

#include <algorithm>
#include <atomic>
#include <cmath>

class SoundBoost
{
public:
    static constexpr int kMinDecibels = -12;
    static constexpr int kMaxDecibels = 30;

    explicit SoundBoost(double sampleRate) : m_release(float(std::exp(-1.0 / (0.1 * std::max(sampleRate, 1.0))))) {}

    /// From any thread; heard at once. At 0 the sound is exactly as recorded.
    void setDecibels(float decibels) { m_gain.store(decibels == 0 ? 1.0f : std::pow(10.0f, decibels / 20.0f)); }

    /// One stereo sample, on the audio thread. Both sides get the same gain, so the balance doesn't move.
    void process(float &left, float &right)
    {
        const float gain = m_gain.load(std::memory_order_relaxed);
        if (gain == 1.0f) {
            m_level = 0;
            return;
        }
        left *= gain;
        right *= gain;
        if (gain < 1.0f)
            return;   // turned down: nothing to ease
        // The loudest recent level: up at once, so nothing gets past, then down over a tenth of a second.
        m_level = std::max({std::abs(left), std::abs(right), m_level * m_release});
        if (m_level > kEasesFrom) {
            const float room = kCeiling - kEasesFrom;
            const float eased = kEasesFrom + room * (1.0f - std::exp((kEasesFrom - m_level) / room));
            left *= eased / m_level;
            right *= eased / m_level;
        }
    }

private:
    static constexpr float kEasesFrom = 0.316f;   // −10 dB
    static constexpr float kCeiling = 0.98f;

    std::atomic<float> m_gain{1.0f};
    const float m_release;
    float m_level = 0;
};
