#pragma once

// Reads a WAV for playback, and cuts one without touching its samples. Port of the Mac WAVCut.

#include <QFile>
#include <QString>

#include <memory>
#include <vector>

class WavFile
{
public:
    /// Null if it isn't a WAV that can be played (PCM or float).
    static std::unique_ptr<WavFile> open(const QString &path);

    int sampleRate = 0, channels = 0, bitDepth = 0;
    qint64 sampleCount = 0;   // per channel

    /// Up to `count` samples per channel from `start`, interleaved, -1…1. Empty past the end.
    std::vector<float> read(qint64 start, qint64 count);

    /// Writes a new WAV with the samples between two times. Chunks such as iXML are carried over, and the
    /// start time in a Broadcast WAV is moved on, so the trim still lines up by timecode. `written` gets the
    /// number of samples per channel.
    static bool cut(const QString &source, const QString &destination, double fromSeconds, double toSeconds,
                    qint64 *written, QString *error);

private:
    QFile m_file;
    qint64 m_dataOffset = 0;
    int m_block = 0;
    bool m_isFloat = false;
};
