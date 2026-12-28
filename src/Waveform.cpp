#include "Waveform.h"

#include "Log.h"
#include "Clip.h"

#include <QElapsedTimer>

#include <algorithm>
#include <cmath>

void Waveform::scan(const std::shared_ptr<Clip> &clip, int bins, const std::shared_ptr<std::atomic<bool>> &cancelled,
                    const std::function<void(const QVector<float> &)> &update)
{
    QElapsedTimer started;
    started.start();
    // Slices cover the video's length, so the strip lines up with the timeline exactly.
    const double fps = std::max(double(clip->frameRate()), 1.0);
    const qint64 span = std::max<qint64>(qint64(std::llround(double(clip->frameCount()) / fps * clip->audioSampleRate())), 1);
    const double samplesPerBin = std::max(double(span) / double(std::max(bins, 1)), 1.0);
    QVector<float> peaks(std::max(bins, 1), 0.0f);

    const qint64 total = qint64(clip->audioSampleCount());
    const qint64 chunk = std::max<qint64>(clip->audioSampleRate(), 1);   // a second at a time
    qint64 position = 0;
    qint64 lastSent = 0;
    AudioChunk piece;
    while (position < total && !cancelled->load()) {
        if (!clip->readAudio(position, quint32(std::min(chunk, total - position)), &piece) || piece.frames == 0)
            break;
        const quint32 ch = piece.channels;
        for (quint32 f = 0; f < piece.frames; f++) {
            const int bin = std::min(int(double(position + f) / samplesPerBin), int(peaks.size()) - 1);
            float peak = peaks[bin];
            for (quint32 c = 0; c < ch; c++)
                peak = std::max(peak, std::abs(piece.interleaved[size_t(f) * ch + c]));
            peaks[bin] = std::min(peak, 1.0f);
        }
        position += piece.frames;
        if (started.elapsed() - lastSent > 250) {
            lastSent = started.elapsed();
            update(peaks);
        }
    }
    if (!cancelled->load()) {
        update(peaks);
        Log::info(QStringLiteral("Waveform read in %1 ms").arg(started.elapsed()));
    }
}

float Waveform::displayLevel(float peak, float boost)
{
    const float db = 20.0f * std::log10(std::max(peak, 1e-5f)) + boost;
    return std::clamp((db + 48.0f) / 48.0f, 0.0f, 1.0f);
}
