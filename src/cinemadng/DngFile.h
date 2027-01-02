#pragma once

// The tags DarnToc needs from one DNG frame. Port of the Mac DNGFile, which leaves developing the picture
// to macOS; here DngPicture does it, so this also reads the sensor's layout and colour.

#include <QIODevice>
#include <QString>

#include <array>
#include <optional>
#include <vector>

struct DngFile
{
    struct Timecode
    {
        int hours = 0, minutes = 0, seconds = 0, frames = 0;
        bool drop = false;
        /// Frames since midnight, counting `quanta` a second.
        int number(int quanta) const;
    };

    enum class Compression { None, LosslessJpeg, LossyJpeg, Other };

    /// How the sensor's values are stored, and what they mean.
    struct Raw
    {
        Compression compression = Compression::None;
        bool littleEndian = true;
        bool isMosaic = false;   // one value per pixel, in the sensor's own colour pattern
        int width = 0, height = 0, bits = 0, samplesPerPixel = 1;
        bool tiled = false;
        int tileWidth = 0, tileHeight = 0;   // strips are as wide as the picture
        std::vector<qint64> offsets, lengths;

        int cropX = 0, cropY = 0;             // the part to show is `width` × `height` of DngFile, from here
        std::array<int, 4> pattern{};         // 0 red, 1 green, 2 blue; the 2 × 2 at the crop's corner
        std::array<double, 4> black{};        // for the same four
        double white = 0;
        std::vector<quint16> linearization;   // empty if the values are linear already

        // Colour. Empty where the file doesn't say.
        std::vector<double> neutral, whiteXY, colorMatrix1, colorMatrix2, analogBalance;
        int illuminant1 = 0, illuminant2 = 0;
        double baselineExposure = 0;
        std::vector<double> toneCurve;        // x, y pairs, linear light in and out
    };

    int width = 0, height = 0;
    int bits = 0;
    QString compression;   // e.g. "uncompressed" or "lossy JPEG"
    QString make, model, cameraLabel, software, lens, reel, dateTime;
    std::optional<double> iso, shutterSeconds, aperture, focalLength, frameRate;
    std::optional<Timecode> timecode;
    Raw raw;

    /// Reads only the header, never the picture. False if it isn't a raw DNG.
    bool read(QIODevice &device);
    /// The same, with a message that names the file.
    static std::optional<DngFile> open(const QString &path, QString *error);
};
