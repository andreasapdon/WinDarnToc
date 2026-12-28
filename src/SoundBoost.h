#pragma once

// Makes the preview's sound louder or quieter. A volume control stops at the recorded level, which doesn't
// help a quiet clip, so quiet sound is raised by the full amount and whatever would go over full scale is
// eased down to just below it. The Mac does the same with Apple's dynamics processor.

#include <algorithm>
#include <atomic>
#include <cmath>

class SoundBoost
{
public:
    static constexpr int kMin = -12, kMax = 30;   // decibels

    explicit SoundBoost(int sampleRate)
        : m_release(std::exp(-1.0f / (0.1f * float(sampleRate)))), m_glide(1 - std::exp(-1.0f / (0.005f * float(sampleRate)))) {}

    /// From any thread; heard at once, even while playing.
    void setDecibels(float decibels) { m_gain.store(decibels == 0 ? 1.0f : std::pow(10.0f, decibels / 20)); }

    /// Start of playback: go straight to the gain now set, and forget what was playing before.
    void restart()
    {
        m_current = m_gain.load();
        m_level = 0;
    }

    /// One stereo sample. At 0 dB it's left exactly as recorded.
    void process(float &left, float &right)
    {
        const float target = m_gain.load(std::memory_order_relaxed);
        // Glide to a new setting over a few milliseconds, so changing it doesn't click.
        m_current = std::abs(target - m_current) < 1e-3f * target ? target : m_current + (target - m_current) * m_glide;
        if (m_current == 1)
            return;
        left *= m_current;
        right *= m_current;
        if (m_current < 1)
            return;
        m_level = std::max(std::max(std::abs(left), std::abs(right)), m_level * m_release);
        const float ease = easing(m_level);
        left *= ease;
        right *= ease;
    }

private:
    /// The gain that brings a level down once it's within `kHeadroom` dB of full scale. The slope starts
    /// at 1 and flattens out, so louder always stays louder but never gets past full scale.
    static float easing(float level)
    {
        constexpr float kHeadroom = 10;
        const float over = 20 * std::log10(std::max(level, 1e-6f)) + kHeadroom;
        if (over <= 0)
            return 1;
        return std::pow(10.0f, (kHeadroom - over - kHeadroom * std::exp(-over / kHeadroom)) / 20);
    }

    const float m_release, m_glide;
    std::atomic<float> m_gain{1};
    float m_current = 1;
    float m_level = 0;   // loudest recent sample, after the gain
};
