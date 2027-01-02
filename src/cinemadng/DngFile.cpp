#include "cinemadng/DngFile.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QMap>

#include <cmath>
#include <cstring>

namespace {

struct Entry
{
    quint16 type = 0;
    quint32 count = 0;
    QByteArray inlined;   // the value itself, or the offset to it
};
using Directory = QMap<quint16, Entry>;

int sizeOf(quint16 type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: return 1;
    case 3: case 8: return 2;
    case 4: case 9: case 11: case 13: return 4;
    case 5: case 10: case 12: return 8;
    default: return 0;
    }
}

/// A TIFF's directories. Every offset and count comes from the file, so nothing is trusted.
class Reader
{
public:
    explicit Reader(QIODevice &device) : m_device(device) {}

    bool little = true;
    quint32 firstDirectory = 0;

    bool start()
    {
        const QByteArray head = bytesAt(0, 8);
        if (head.size() != 8 || (!head.startsWith("II") && !head.startsWith("MM")))
            return false;
        little = head[0] == 'I';
        firstDirectory = quint32(integer(head, 4, 4));
        return integer(head, 2, 2) == 42;
    }

    quint64 integer(const QByteArray &b, qsizetype at, int size) const
    {
        quint64 value = 0;
        for (int i = 0; i < size; i++)
            value = value << 8 | quint8(b[at + (little ? size - 1 - i : i)]);
        return value;
    }

    QByteArray bytesAt(qint64 offset, qint64 count)
    {
        if (offset < 0 || count < 0 || !m_device.seek(offset))
            return {};
        const QByteArray b = m_device.read(count);
        return b.size() == count ? b : QByteArray();
    }

    bool directory(qint64 offset, Directory *out)
    {
        const QByteArray head = bytesAt(offset, 2);
        if (head.size() != 2)
            return false;
        const int count = int(integer(head, 0, 2));
        const QByteArray b = bytesAt(offset + 2, count * 12);
        if (count == 0 || b.isEmpty())
            return false;
        for (int i = 0; i < count; i++) {
            const qsizetype at = i * 12;
            out->insert(quint16(integer(b, at, 2)), {quint16(integer(b, at + 2, 2)), quint32(integer(b, at + 4, 4)), b.mid(at + 8, 4)});
        }
        return true;
    }

    QByteArray bytes(const Entry &entry)
    {
        const int size = sizeOf(entry.type);
        if (size == 0 || entry.count == 0 || entry.count > 65536)
            return {};
        const qint64 length = qint64(size) * entry.count;
        return length <= 4 ? entry.inlined.left(length) : bytesAt(qint64(integer(entry.inlined, 0, 4)), length);
    }

    std::vector<double> numbers(const Directory &directory, quint16 tag)
    {
        std::vector<double> out;
        const auto it = directory.constFind(tag);
        if (it == directory.constEnd())
            return out;
        const QByteArray b = bytes(*it);
        const int size = sizeOf(it->type);
        for (qsizetype i = 0; size > 0 && i + size <= b.size(); i += size) {
            switch (it->type) {
            case 1: case 3: case 4: case 13: out.push_back(double(integer(b, i, size))); break;
            case 5:
                if (const quint64 d = integer(b, i + 4, 4))
                    out.push_back(double(integer(b, i, 4)) / double(d));
                break;
            case 9: out.push_back(qint32(quint32(integer(b, i, 4)))); break;
            case 10:
                if (const qint32 d = qint32(quint32(integer(b, i + 4, 4))))
                    out.push_back(double(qint32(quint32(integer(b, i, 4)))) / d);
                break;
            case 11: {
                const quint32 raw = quint32(integer(b, i, 4));
                float f;
                std::memcpy(&f, &raw, 4);
                out.push_back(f);
                break;
            }
            case 12: {
                const quint64 raw = integer(b, i, 8);
                double f;
                std::memcpy(&f, &raw, 8);
                out.push_back(f);
                break;
            }
            default: return out;
            }
        }
        for (double &d : out)
            if (!std::isfinite(d))
                d = 0;
        return out;
    }

    std::optional<double> number(const Directory &directory, quint16 tag)
    {
        const std::vector<double> all = numbers(directory, tag);
        return all.empty() ? std::nullopt : std::optional<double>(all.front());
    }

    /// A whole number from a file, held to what fits.
    int whole(const Directory &directory, quint16 tag, int otherwise)
    {
        const auto n = number(directory, tag);
        return n ? int(std::clamp(*n, -1e9, 1e9)) : otherwise;
    }

    QString text(const Directory &directory, quint16 tag)
    {
        const auto it = directory.constFind(tag);
        if (it == directory.constEnd() || (it->type != 2 && it->type != 1))
            return {};
        const QByteArray b = bytes(*it);
        return QString::fromUtf8(b.constData(), qstrnlen(b.constData(), size_t(b.size()))).trimmed();
    }

    /// Walks the JPEG's markers to its frame header: type 3 is lossless, the rest aren't.
    bool isLosslessJpeg(qint64 start)
    {
        if (!m_device.seek(start))
            return false;
        const QByteArray b = m_device.read(65536);
        const auto at = [&b](qsizetype i) { return quint8(b[i]); };
        for (qsizetype i = 2; i + 4 <= b.size() && at(i) == 0xFF; i += 2 + at(i + 2) * 256 + at(i + 3)) {
            const quint8 marker = at(i + 1);
            if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)
                return marker == 0xC3;
        }
        return false;
    }

private:
    QIODevice &m_device;
};

/// SMPTE 331M binary coded decimal: frames, seconds, minutes, hours.
std::optional<DngFile::Timecode> timecodeFrom(const QByteArray &b)
{
    if (b.size() < 8)
        return std::nullopt;
    const auto bcd = [&b](int i, int tens) {
        const int units = b[i] & 15;
        return units > 9 ? -1 : ((quint8(b[i]) >> 4) & tens) * 10 + units;
    };
    const DngFile::Timecode t{bcd(3, 3), bcd(2, 7), bcd(1, 7), bcd(0, 3), (b[0] & 0x40) != 0};
    if (t.hours < 0 || t.hours > 23 || t.minutes < 0 || t.minutes > 59 || t.seconds < 0 || t.seconds > 59 || t.frames < 0)
        return std::nullopt;
    return t;
}

/// How the sensor's values are laid out. What's missing or odd is left for DngPicture to refuse.
void readRaw(Reader &reader, const Directory &main, const Directory &raw, DngFile *file)
{
    DngFile::Raw &out = file->raw;
    out.littleEndian = reader.little;
    out.width = reader.whole(raw, 256, 0);
    out.height = reader.whole(raw, 257, 0);
    out.bits = reader.whole(raw, 258, 0);
    out.samplesPerPixel = reader.whole(raw, 277, 1);
    out.tiled = raw.contains(324);
    out.tileWidth = out.tiled ? reader.whole(raw, 322, 0) : out.width;
    out.tileHeight = out.tiled ? reader.whole(raw, 323, 0) : std::min(reader.whole(raw, 278, out.height), out.height);
    for (double n : reader.numbers(raw, out.tiled ? 324 : 273)) out.offsets.push_back(qint64(n));
    for (double n : reader.numbers(raw, out.tiled ? 325 : 279)) out.lengths.push_back(qint64(n));

    // The colour pattern and black levels count from the active area's corner; the crop does too.
    const std::vector<double> active = reader.numbers(raw, 50829), origin = reader.numbers(raw, 50719);
    const int left = active.size() == 4 ? int(active[1]) : 0, top = active.size() == 4 ? int(active[0]) : 0;
    const bool cropped = raw.contains(50720) && origin.size() == 2;
    const int dx = cropped ? int(origin[0]) : 0, dy = cropped ? int(origin[1]) : 0;
    out.cropX = left + dx;
    out.cropY = top + dy;

    const std::vector<double> repeat = reader.numbers(raw, 33421), pattern = reader.numbers(raw, 33422);
    out.isMosaic = reader.whole(raw, 262, 0) == 32803 && repeat == std::vector<double>{2, 2} && pattern.size() == 4;
    const std::vector<double> blackRepeat = reader.numbers(raw, 50713), black = reader.numbers(raw, 50714);
    const int rows = blackRepeat.size() == 2 ? std::clamp(int(blackRepeat[0]), 1, 64) : 1;
    const int columns = blackRepeat.size() == 2 ? std::clamp(int(blackRepeat[1]), 1, 64) : 1;
    for (int i = 0; i < 4; i++) {
        const int x = std::max(dx, 0) + i % 2, y = std::max(dy, 0) + i / 2;
        if (out.isMosaic)
            out.pattern[size_t(i)] = int(pattern[size_t(y % 2 * 2 + x % 2)]);
        const size_t at = size_t(y % rows * columns + x % columns);
        out.black[size_t(i)] = at < black.size() ? black[at] : black.empty() ? 0 : black.front();
    }
    for (double n : reader.numbers(raw, 50712)) out.linearization.push_back(quint16(std::clamp(n, 0.0, 65535.0)));
    out.white = reader.number(raw, 50717).value_or(std::exp2(std::clamp(out.bits, 1, 16)) - 1);

    out.neutral = reader.numbers(main, 50728);
    out.whiteXY = reader.numbers(main, 50729);
    out.colorMatrix1 = reader.numbers(main, 50721);
    out.colorMatrix2 = reader.numbers(main, 50722);
    out.analogBalance = reader.numbers(main, 50727);
    out.illuminant1 = reader.whole(main, 50778, 0);
    out.illuminant2 = reader.whole(main, 50779, 0);
    out.baselineExposure = std::clamp(reader.number(main, 50730).value_or(0), -10.0, 10.0);
    out.toneCurve = reader.numbers(main, 50940);
}

} // namespace

int DngFile::Timecode::number(int quanta) const
{
    const int total = hours * 60 + minutes;
    const int n = (total * 60 + seconds) * quanta + frames;
    return drop && quanta % 30 == 0 ? n - quanta / 15 * (total - total / 10) : n;
}

bool DngFile::read(QIODevice &device)
{
    Reader reader(device);
    Directory main;
    if (!reader.start() || !reader.directory(reader.firstDirectory, &main) || !main.contains(50706))   // DNGVersion
        return false;

    // The raw picture may be in a sub-directory, with a thumbnail in the first.
    QList<Directory> directories{main};
    const std::vector<double> subs = reader.numbers(main, 330);
    for (size_t i = 0; i < subs.size() && i < 16; i++) {
        Directory sub;
        if (reader.directory(qint64(subs[i]), &sub))
            directories << sub;
    }
    const Directory *found = nullptr;
    for (const Directory &d : std::as_const(directories)) {
        const int kind = reader.whole(d, 262, 0);
        if (kind != 32803 && kind != 34892)
            continue;
        if (reader.whole(d, 254, 0) == 0) {   // the main picture, not a smaller copy
            found = &d;
            break;
        }
        if (!found)
            found = &d;
    }
    if (!found)
        return false;
    readRaw(reader, main, *found, this);

    // The camera's own crop, without the sensor's edge pixels, if it gives one.
    const std::vector<double> crop = reader.numbers(*found, 50720);
    width = crop.size() == 2 ? int(std::clamp(crop[0], 0.0, 1e6)) : raw.width;
    height = crop.size() == 2 ? int(std::clamp(crop[1], 0.0, 1e6)) : raw.height;
    if (width <= 0 || height <= 0)
        return false;
    bits = raw.bits;
    switch (const int code = reader.whole(*found, 259, 1)) {
    case 1: raw.compression = Compression::None; compression = QStringLiteral("uncompressed"); break;
    case 7:
        if (!raw.offsets.empty() && reader.isLosslessJpeg(raw.offsets.front())) {
            raw.compression = Compression::LosslessJpeg;
            compression = QStringLiteral("lossless JPEG");
        } else {
            raw.compression = Compression::LossyJpeg;
            compression = QStringLiteral("lossy JPEG");
        }
        break;
    case 34892: raw.compression = Compression::Other; compression = QStringLiteral("lossy JPEG"); break;
    default: raw.compression = Compression::Other; compression = QStringLiteral("compression %1").arg(code); break;
    }

    make = reader.text(main, 271);
    model = reader.text(main, 272);
    if (model.isEmpty())
        model = reader.text(main, 50708);
    software = reader.text(main, 305);
    cameraLabel = reader.text(main, 51105);
    reel = reader.text(main, 51081);
    // A frame rate is a signed fraction; anything outlandish is treated as missing.
    frameRate = reader.number(main, 51044);
    if (frameRate && (*frameRate < 1 || *frameRate > 1000))
        frameRate.reset();
    if (main.contains(51043))
        timecode = timecodeFrom(reader.bytes(main.value(51043)));

    Directory exif;
    if (const auto at = reader.number(main, 34665))
        reader.directory(qint64(*at), &exif);
    const auto value = [&](quint16 tag) { const auto n = reader.number(exif, tag); return n ? n : reader.number(main, tag); };
    const auto text = [&](quint16 tag) { const QString s = reader.text(exif, tag); return s.isEmpty() ? reader.text(main, tag) : s; };
    iso = value(34855);
    shutterSeconds = value(33434);
    aperture = value(33437);
    if (aperture && *aperture <= 0) aperture.reset();         // 0 from a manual lens
    focalLength = value(37386);
    if (focalLength && *focalLength <= 0) focalLength.reset();   // the same
    lens = text(42036);
    dateTime = text(36867);
    if (dateTime.isEmpty())
        dateTime = reader.text(main, 306);
    return true;
}

std::optional<DngFile> DngFile::open(const QString &path, QString *error)
{
    QFile file(path);
    DngFile dng;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(), file.errorString());
        return std::nullopt;
    }
    if (!dng.read(file)) {
        if (error) *error = QCoreApplication::translate("DngClip", "%1 isn't a raw DNG file.").arg(QFileInfo(path).fileName());
        return std::nullopt;
    }
    return dng;
}
