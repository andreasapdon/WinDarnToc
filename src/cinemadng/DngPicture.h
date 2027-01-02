#pragma once

// Turns a DNG frame's sensor data into a picture. The Mac leaves this to macOS's raw decoder; Windows and
// Linux have none to rely on, so it's done here from what the DNG standard says about each tag.

#include "WhiteBalance.h"
#include "cinemadng/DngFile.h"

#include <QImage>

#include <functional>
#include <memory>

class DngPicture
{
public:
    /// Reads and decompresses a frame. Null if it's damaged or a kind that can't be shown.
    static std::shared_ptr<const DngPicture> load(const QString &path);

    /// `divisor` is 1, 2, 4 or 8. Exposure is in stops.
    QImage develop(int divisor, float stops, const WhiteBalance &balance) const;

    const DngFile &file() const { return m_file; }
    /// The sensor's values as stored, before any correction. `file().raw` says how many and what they mean.
    const quint16 *samples() const { return m_samples.get(); }

    /// The colour temperature and tint it was shot at, from the camera's own white balance and colour data.
    struct Shot { double kelvin = 0, tint = 0; };
    static std::optional<Shot> shotBalance(const DngFile &file);

    /// Decodes one tile or strip into `count` samples.
    static bool decodeTile(const DngFile::Raw &raw, const quint8 *data, size_t length, int rowSamples, quint16 *out, size_t count);

private:
    DngFile m_file;
    std::unique_ptr<quint16[]> m_samples;
};

/// Runs `work` for 0 up to `count` on several threads, this one included, and waits. Safe to nest.
void dngParallel(int count, const std::function<void(int)> &work);
