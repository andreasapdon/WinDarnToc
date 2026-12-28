#include "AudioPlayer.h"

#include "Log.h"
#include "Clip.h"
#include "SoundBoost.h"

#include <QAudioDevice>
#include <QAudioSink>
#include <QIODevice>
#include <QMediaDevices>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

// The generator is the QIODevice the audio sink pulls from. A producer thread reads the clip,
// mixes to stereo, resamples to the output rate at the shuttle speed, and keeps ~0.4 s queued.

class AudioPlayer::Generator : public QIODevice
{
public:
    Generator(std::shared_ptr<Clip> clip, const QAudioFormat &format)
        : m_clip(std::move(clip)), m_format(format), m_boost(format.sampleRate())
    {
        m_outRate = format.sampleRate();
        m_outChannels = format.channelCount();
        m_bytesPerSample = format.bytesPerSample();
        m_targetFrames = size_t(m_outRate * 0.4);
        m_thread = std::thread([this] { produceLoop(); });
    }

    ~Generator() override
    {
        {
            std::lock_guard<std::mutex> lock(m_lock);
            m_quit = true;
        }
        m_wake.notify_all();
        m_thread.join();
    }

    /// Starts producing from source sample `start` (fractional), moving `step` source samples per
    /// output frame, until `limit` (exclusive forwards, inclusive backwards).
    void begin(double start, double step, double limit)
    {
        {
            std::lock_guard<std::mutex> lock(m_lock);
            m_generation++;
            m_ring.clear();
            m_boost.restart();
            m_pos = start;
            m_step = step;
            m_limit = limit;
            m_running = true;
            m_finished = false;
        }
        m_wake.notify_all();
        // Give the producer a moment to queue some sound so playback doesn't start with a gap.
        std::unique_lock<std::mutex> lock(m_lock);
        m_filled.wait_for(lock, std::chrono::milliseconds(150),
                          [this] { return m_ring.size() >= 2048 * 2 || m_finished; });
    }

    void end()
    {
        std::lock_guard<std::mutex> lock(m_lock);
        m_generation++;
        m_running = false;
        m_ring.clear();
    }

    void setBoost(float decibels) { m_boost.setDecibels(decibels); }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return 1 << 20; }   // never "out of data": silence fills gaps

protected:
    qint64 readData(char *data, qint64 maxlen) override
    {
        const qint64 frameBytes = qint64(m_bytesPerSample) * m_outChannels;
        if (frameBytes <= 0)
            return 0;
        const qint64 frames = maxlen / frameBytes;
        std::memset(data, 0, size_t(frames * frameBytes));
        {
            std::lock_guard<std::mutex> lock(m_lock);
            const qint64 available = qint64(m_ring.size() / 2);
            const qint64 n = qMin(frames, available);
            for (qint64 f = 0; f < n; f++) {
                float left = m_ring[0], right = m_ring[1];
                m_ring.pop_front();
                m_ring.pop_front();
                m_boost.process(left, right);
                writeFrame(data + f * frameBytes, left, right);
            }
        }
        m_wake.notify_all();
        return frames * frameBytes;
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    void writeFrame(char *out, float left, float right) const
    {
        for (int c = 0; c < m_outChannels; c++) {
            float v = 0;
            if (m_outChannels == 1) v = 0.5f * (left + right);
            else if (c == 0) v = left;
            else if (c == 1) v = right;
            switch (m_format.sampleFormat()) {
            case QAudioFormat::Float: std::memcpy(out + c * 4, &v, 4); break;
            case QAudioFormat::Int16: { const qint16 s = qint16(qBound(-1.0f, v, 1.0f) * 32767.0f); std::memcpy(out + c * 2, &s, 2); break; }
            case QAudioFormat::Int32: { const qint32 s = qint32(qBound(-1.0f, v, 1.0f) * 2147483647.0f); std::memcpy(out + c * 4, &s, 4); break; }
            case QAudioFormat::UInt8: { out[c] = char(quint8(qBound(-1.0f, v, 1.0f) * 127.0f + 128.0f)); break; }
            default: break;
            }
        }
    }

    // ---- Producer (own thread) ----

    void produceLoop()
    {
        std::vector<float> block;
        for (;;) {
            double pos, step, limit;
            quint64 generation;
            {
                std::unique_lock<std::mutex> lock(m_lock);
                m_wake.wait(lock, [this] {
                    return m_quit || (m_running && !m_finished && m_ring.size() / 2 < m_targetFrames);
                });
                if (m_quit)
                    return;
                pos = m_pos; step = m_step; limit = m_limit; generation = m_generation;
            }

            // Generate a block outside the lock (reading the clip can take a few ms).
            block.clear();
            bool finished = false;
            for (int i = 0; i < 2048; i++) {
                if (step > 0 ? pos >= limit : pos < limit) {
                    finished = true;
                    break;
                }
                const qint64 i0 = qint64(std::floor(pos));
                const float frac = float(pos - double(i0));
                float l0, r0, l1, r1;
                if (!sourceFrame(i0, step, l0, r0) || !sourceFrame(i0 + 1, step, l1, r1)) {
                    finished = true;
                    break;
                }
                block.push_back(l0 + (l1 - l0) * frac);
                block.push_back(r0 + (r1 - r0) * frac);
                pos += step;
            }

            {
                std::lock_guard<std::mutex> lock(m_lock);
                if (generation != m_generation)
                    continue;   // play/stop came in meanwhile: discard
                m_ring.insert(m_ring.end(), block.begin(), block.end());
                m_pos = pos;
                if (finished)
                    m_finished = true;
            }
            m_filled.notify_all();
        }
    }

    /// One source sample frame mixed to stereo, read through a cache of a chunk at a time.
    bool sourceFrame(qint64 index, double step, float &left, float &right)
    {
        const qint64 total = qint64(m_clip->audioSampleCount());
        if (index < 0 || index >= total) {
            left = right = 0;
            return index >= -1 && index <= total;   // tolerate one past either end for interpolation
        }
        if (index < m_cacheStart || index >= m_cacheStart + m_cacheFrames) {
            const qint64 chunk = qMax<qint64>(qint64(std::abs(step) * m_outRate * 0.5), 8192);
            const qint64 start = step > 0 ? index : qMax<qint64>(index - chunk + 2, 0);
            if (!fillCache(start, qMin(chunk, total - start)))
                return false;
            if (index < m_cacheStart || index >= m_cacheStart + m_cacheFrames)
                return false;
        }
        const size_t at = size_t(index - m_cacheStart) * 2;
        left = m_cache[at];
        right = m_cache[at + 1];
        return true;
    }

    bool fillCache(qint64 start, qint64 count)
    {
        m_cache.clear();
        m_cacheStart = start;
        m_cacheFrames = 0;
        AudioChunk piece;
        while (m_cacheFrames < count) {
            if (!m_clip->readAudio(start + m_cacheFrames, quint32(count - m_cacheFrames), &piece) || piece.frames == 0)
                break;
            const quint32 ch = piece.channels;
            for (quint32 f = 0; f < piece.frames; f++) {
                const float l = piece.interleaved[size_t(f) * ch];
                const float r = ch >= 2 ? piece.interleaved[size_t(f) * ch + 1] : l;
                m_cache.push_back(l);
                m_cache.push_back(r);
            }
            m_cacheFrames += piece.frames;
        }
        return m_cacheFrames > 0;
    }

    std::shared_ptr<Clip> m_clip;
    QAudioFormat m_format;
    SoundBoost m_boost;   // applied as the sound goes out, so a change isn't held up by what's queued
    int m_outRate = 48000;
    int m_outChannels = 2;
    int m_bytesPerSample = 4;
    size_t m_targetFrames = 19200;

    std::thread m_thread;
    std::mutex m_lock;
    std::condition_variable m_wake;
    std::condition_variable m_filled;
    bool m_quit = false;
    bool m_running = false;
    bool m_finished = false;
    quint64 m_generation = 0;
    double m_pos = 0, m_step = 1, m_limit = 0;
    std::deque<float> m_ring;   // interleaved stereo at the output rate

    // Producer-thread only.
    std::vector<float> m_cache;  // interleaved stereo source samples
    qint64 m_cacheStart = 0;
    qint64 m_cacheFrames = 0;
};

// ---------------------------------------------------------------------------------------------

std::unique_ptr<AudioPlayer> AudioPlayer::create(std::shared_ptr<Clip> clip)
{
    if (!clip || !clip->hasAudio())
        return nullptr;
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (device.isNull()) {
        Log::warning(QStringLiteral("No audio output device: playback will be silent"));
        return nullptr;
    }
    QAudioFormat format;
    format.setSampleRate(device.preferredFormat().sampleRate() > 0 ? device.preferredFormat().sampleRate() : 48000);
    format.setChannelCount(2);
    format.setSampleFormat(QAudioFormat::Float);
    if (!device.isFormatSupported(format)) {
        format.setSampleFormat(QAudioFormat::Int16);
        if (!device.isFormatSupported(format))
            format = device.preferredFormat();
    }
    Log::info(QStringLiteral("Audio output: %1, %2 Hz, %3 ch").arg(device.description())
                  .arg(format.sampleRate()).arg(format.channelCount()));
    return std::unique_ptr<AudioPlayer>(new AudioPlayer(std::move(clip), format, device));
}

AudioPlayer::AudioPlayer(std::shared_ptr<Clip> clip, const QAudioFormat &format, const QAudioDevice &device)
    : m_clip(std::move(clip)), m_format(format)
{
    m_generator = new Generator(m_clip, m_format);
    m_generator->open(QIODevice::ReadOnly);
    m_sink = new QAudioSink(device, m_format, this);
    m_sink->setBufferSize(m_format.bytesForDuration(100'000));   // 100 ms
}

AudioPlayer::~AudioPlayer()
{
    m_sink->stop();
    delete m_sink;
    m_sink = nullptr;
    delete m_generator;
}

void AudioPlayer::play(int fromFrame, int toFrame, double frameRate, double rate)
{
    if (frameRate <= 0 || rate == 0)
        return;
    m_sink->stop();
    const double clipRate = m_clip->audioSampleRate();
    const double total = double(m_clip->audioSampleCount());
    const auto sample = [&](int frame) { return qBound(0.0, std::round(frame / frameRate * clipRate), total); };
    const double speed = qMin(std::abs(rate), 32.0);
    const double step = (rate < 0 ? -speed : speed) * clipRate / m_format.sampleRate();
    if (rate < 0)
        m_generator->begin(sample(fromFrame + 1) - 1, step, sample(toFrame));
    else
        m_generator->begin(sample(fromFrame), step, sample(toFrame + 1));
    m_sink->start(m_generator);
}

void AudioPlayer::stop()
{
    m_sink->stop();
    m_generator->end();
}

void AudioPlayer::setBoost(float decibels) { m_generator->setBoost(decibels); }

void AudioPlayer::setMuted(bool muted)
{
    m_sink->setVolume(muted ? 0.0 : 1.0);
}
