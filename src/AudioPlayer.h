#pragma once

// Streams a clip's embedded audio to the default output in short chunks, so long clips never need
// to be held in memory. Plays forwards or backwards at any shuttle speed (J/K/L).
// Port of the Mac ClipAudioPlayer. Difference: the Mac uses a pitch-preserving time-stretch when
// shuttling; here speed changes pitch (varispeed) for now. Normal speed is untouched either way.

#include <QAudioFormat>
#include <QObject>

#include <memory>

class Clip;
class QAudioDevice;
class QAudioSink;

class AudioPlayer : public QObject
{
    Q_OBJECT
public:
    /// Null if the clip has no audio or there's no output device. Create on the GUI thread.
    static std::unique_ptr<AudioPlayer> create(std::shared_ptr<Clip> clip);
    ~AudioPlayer() override;

    /// Plays the sound of video frames `fromFrame` through `toFrame` (inclusive) at `rate` × normal speed.
    /// A negative rate plays backwards, from the end of `fromFrame` down to the start of `toFrame`.
    void play(int fromFrame, int toFrame, double frameRate, double rate);
    void stop();
    void setMuted(bool muted);
    /// Preview gain in decibels, heard at once even while playing.
    void setBoost(float decibels);

    class Generator;

private:
    AudioPlayer(std::shared_ptr<Clip> clip, const QAudioFormat &format, const QAudioDevice &device);

    std::shared_ptr<Clip> m_clip;
    QAudioFormat m_format;
    QAudioSink *m_sink = nullptr;
    Generator *m_generator = nullptr;
};
