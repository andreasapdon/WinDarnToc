#include "cinemadng/DngPicture.h"

#include "ColourMath.h"
#include "cinemadng/JPEG12.h"
#include "cinemadng/LosslessJpeg.h"

#include <QBuffer>
#include <QFile>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>

#include <atomic>
#include <cmath>

using namespace ColourMath;

// ---- Threads ---------------------------------------------------------------------------------

void dngParallel(int count, const std::function<void(int)> &work)
{
    static QThreadPool pool;   // its own: the app's shared one is full of things that wait for frames
    std::atomic<int> next{0};
    const auto run = [&] {
        for (int i; (i = next.fetch_add(1)) < count;)
            work(i);
    };
    // Only helpers that start at once are used, so there's never a wait for a thread.
    QSemaphore finished;
    int helpers = 0;
    for (int i = 1; i < std::min(count, QThread::idealThreadCount()); i++)
        if (pool.tryStart([&] { run(); finished.release(); }))
            helpers++;
    run();
    finished.acquire(helpers);
}

// ---- Reading the sensor's values -------------------------------------------------------------

namespace {
/// Values packed without gaps, highest bit first, each row starting on a whole byte.
bool unpack(const quint8 *data, size_t length, int bits, int rowSamples, quint16 *out, size_t count)
{
    const size_t rowBytes = (size_t(rowSamples) * size_t(bits) + 7) / 8;
    const size_t rows = count / size_t(rowSamples);
    if (rows * rowBytes > length)
        return false;
    for (size_t y = 0; y < rows; y++) {
        const quint8 *p = data + y * rowBytes;
        quint32 held = 0;
        int available = 0;
        for (int x = 0; x < rowSamples; x++) {
            while (available < bits) {
                held = held << 8 | *p++;
                available += 8;
            }
            available -= bits;
            *out++ = quint16(held >> available & ((1u << bits) - 1));
        }
    }
    return true;
}
}

bool DngPicture::decodeTile(const DngFile::Raw &raw, const quint8 *data, size_t length, int rowSamples, quint16 *out, size_t count)
{
    switch (raw.compression) {
    case DngFile::Compression::LossyJpeg:    return DarnTocDecodeJPEG12(data, length, out, count);
    case DngFile::Compression::LosslessJpeg: return decodeLosslessJpeg(data, length, out, count);
    case DngFile::Compression::Other:        return false;
    case DngFile::Compression::None:         break;
    }
    if (raw.bits != 16)
        return raw.bits >= 8 && raw.bits < 16 && unpack(data, length, raw.bits, rowSamples, out, count);
    if (count * 2 > length)
        return false;
    const int low = raw.littleEndian ? 0 : 1;
    for (size_t i = 0; i < count; i++)
        out[i] = quint16(data[i * 2 + size_t(low)] | data[i * 2 + size_t(1 - low)] << 8);
    return true;
}

std::shared_ptr<const DngPicture> DngPicture::load(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 1'000'000'000)
        return nullptr;
    QByteArray bytes = file.readAll();
    QBuffer buffer(&bytes);
    auto picture = std::make_shared<DngPicture>();
    if (!buffer.open(QIODevice::ReadOnly) || !picture->m_file.read(buffer))
        return nullptr;

    const DngFile &dng = picture->m_file;
    const DngFile::Raw &raw = dng.raw;
    constexpr int kMaxSide = 32768;
    if (!raw.isMosaic || raw.samplesPerPixel != 1 || raw.width < 16 || raw.height < 16 || raw.width > kMaxSide || raw.height > kMaxSide
        || qint64(raw.width) * raw.height > 200'000'000 || raw.tileWidth < 1 || raw.tileWidth > kMaxSide || raw.tileHeight < 1
        || raw.tileHeight > kMaxSide || raw.cropX < 0 || raw.cropY < 0 || dng.width < 16 || dng.height < 16
        || raw.cropX > raw.width - dng.width || raw.cropY > raw.height - dng.height)
        return nullptr;
    for (int colour : raw.pattern)
        if (colour < 0 || colour > 2)
            return nullptr;
    const int across = (raw.width + raw.tileWidth - 1) / raw.tileWidth, down = (raw.height + raw.tileHeight - 1) / raw.tileHeight;
    const int tiles = across * down;
    if (raw.offsets.size() != size_t(tiles) || raw.lengths.size() != size_t(tiles) || tiles > 65536)
        return nullptr;
    for (int i = 0; i < tiles; i++)
        if (raw.offsets[size_t(i)] <= 0 || raw.lengths[size_t(i)] <= 0 || raw.offsets[size_t(i)] > bytes.size() - raw.lengths[size_t(i)])
            return nullptr;

    picture->m_samples.reset(new quint16[size_t(raw.width) * size_t(raw.height)]);
    quint16 *samples = picture->m_samples.get();
    const auto *data = reinterpret_cast<const quint8 *>(bytes.constData());
    std::atomic<bool> good{true};
    dngParallel(tiles, [&](int i) {
        const int x = i % across * raw.tileWidth, y = i / across * raw.tileHeight;
        const int columns = std::min(raw.tileWidth, raw.width - x), rows = std::min(raw.tileHeight, raw.height - y);
        // Tiles are always stored whole. The last strip has only the rows that are left.
        const size_t count = size_t(raw.tileWidth) * size_t(raw.tiled ? raw.tileHeight : rows);
        std::vector<quint16> tile(count);
        if (!good || !decodeTile(raw, data + raw.offsets[size_t(i)], size_t(raw.lengths[size_t(i)]), raw.tileWidth, tile.data(), count)) {
            good = false;
            return;
        }
        for (int r = 0; r < rows; r++)
            std::copy_n(tile.data() + size_t(r) * size_t(raw.tileWidth), columns, samples + size_t(y + r) * size_t(raw.width) + x);
    });
    return good ? picture : nullptr;
}

// ---- Colour ----------------------------------------------------------------------------------

namespace {
/// Kelvin for the light sources DNG's colour matrices are measured under (EXIF's LightSource values).
double kelvinOf(int illuminant)
{
    switch (illuminant) {
    case 3: case 17: case 24: return illuminant == 24 ? 3200 : 2856;
    case 2: case 14: return 4150;
    case 1: case 4: case 9: case 18: case 20: return illuminant == 18 ? 4874 : 5503;
    case 10: case 19: case 21: return 6504;
    case 11: case 22: return 7504;
    case 12: return 6430;
    case 13: case 23: return 5003;
    case 15: return 3450;
    default: return 0;
    }
}

/// From the eye's XYZ to what the camera's sensor sees. It depends on the light.
class CameraMatrix
{
public:
    explicit CameraMatrix(const DngFile::Raw &raw)
    {
        m_first = matrix(raw.colorMatrix1, raw.analogBalance);
        m_second = matrix(raw.colorMatrix2, raw.analogBalance);
        m_kelvin1 = kelvinOf(raw.illuminant1);
        m_kelvin2 = kelvinOf(raw.illuminant2);
    }
    bool isKnown() const { return m_first || m_second; }
    M3 at(double mired) const
    {
        if (!m_first || !m_second || m_kelvin1 <= 0 || m_kelvin2 <= 0 || m_kelvin1 == m_kelvin2)
            return m_second ? *m_second : *m_first;
        const double one = 1e6 / m_kelvin1, two = 1e6 / m_kelvin2;
        const double share = std::clamp((mired - two) / (one - two), 0.0, 1.0);   // of the first
        M3 out{};
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                out[r][c] = (*m_first)[r][c] * share + (*m_second)[r][c] * (1 - share);
        return out;
    }

private:
    static std::optional<M3> matrix(const std::vector<double> &n, const std::vector<double> &balance)
    {
        if (n.size() != 9)
            return std::nullopt;
        M3 m{};
        for (int i = 0; i < 9; i++)
            m[i / 3][i % 3] = n[size_t(i)] * (balance.size() == 3 ? balance[size_t(i / 3)] : 1);
        return std::abs(determinant(m)) < 1e-6 ? std::nullopt : std::optional<M3>(m);
    }
    std::optional<M3> m_first, m_second;
    double m_kelvin1 = 0, m_kelvin2 = 0;
};

/// The light it was shot in: the white that gives the camera's neutral. Nothing if the file doesn't say.
std::optional<Temperature> shotLight(const DngFile::Raw &raw, const CameraMatrix &camera)
{
    if (raw.whiteXY.size() == 2 && raw.whiteXY[0] > 0 && raw.whiteXY[1] > 0)
        return temperatureOf({raw.whiteXY[0], raw.whiteXY[1]});
    if (raw.neutral.size() != 3 || !camera.isKnown())
        return std::nullopt;
    // The matrix depends on the light being looked for, so go round until it settles.
    Temperature light{200, 0};
    for (int i = 0; i < 20; i++) {
        const V3 w = multiply(inverse(camera.at(light.mired)), V3{raw.neutral[0], raw.neutral[1], raw.neutral[2]});
        const double sum = w[0] + w[1] + w[2];
        if (!(sum > 0) || !(w[0] > 0) || !(w[1] > 0))
            return std::nullopt;
        const Temperature found = temperatureOf({w[0] / sum, w[1] / sum});
        const bool settled = std::abs(found.mired - light.mired) < 0.05;
        light = found;
        if (settled)
            break;
    }
    return light;
}

/// What each sensor colour is multiplied by, and how the result becomes linear Rec.709.
struct Recipe { V3 gain{1, 1, 1}; M3 matrix{V3{1, 0, 0}, V3{0, 1, 0}, V3{0, 0, 1}}; };

Recipe recipeFor(const DngFile::Raw &raw, const WhiteBalance &balance)
{
    Recipe out;
    const CameraMatrix camera(raw);
    const auto light = shotLight(raw, camera);
    V3 neutral{1, 1, 1};
    if (light && camera.isKnown()) {
        // Assuming a cooler light than there was makes the picture warmer.
        const double mired = std::clamp(light->mired - balance.warmth, kMinMired, kMaxMired);
        const V3 from = white(mired, light->duv + balance.tint / 3000.0);
        const M3 toCamera = camera.at(mired);
        neutral = multiply(toCamera, from);
        if (neutral[0] > 0 && neutral[1] > 0 && neutral[2] > 0) {
            const M3 toScreen = multiply(inverse(rec709ToXyz()), adaptation(from, xyz({0.3127, 0.3290})));
            out.matrix = multiply(multiply(toScreen, inverse(toCamera)), diagonal(neutral));
        } else {
            neutral = {1, 1, 1};
        }
    } else {
        if (raw.neutral.size() == 3 && raw.neutral[0] > 0 && raw.neutral[1] > 0 && raw.neutral[2] > 0)
            neutral = {raw.neutral[0], raw.neutral[1], raw.neutral[2]};
        const WhiteBalance::Matrix change = balance.matrix(WhiteBalance::Primaries::Rec709);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                out.matrix[r][c] = change[r][c];
    }
    const double most = std::max({neutral[0], neutral[1], neutral[2]});
    for (int c = 0; c < 3; c++)
        out.gain[c] = most / neutral[c];
    return out;
}

/// Light to light through the camera's tone curve, or a gentle one of ours, then to the screen's 8 bits.
constexpr int kToneSize = 1 << 16;
std::vector<quint8> toneTable(const std::vector<double> &recorded, double gain)
{
    std::vector<V2> points;
    if (recorded.size() >= 4 && recorded.size() % 2 == 0) {
        for (size_t i = 0; i < recorded.size(); i += 2)
            points.push_back({recorded[i], recorded[i + 1]});
        for (size_t i = 1; i < points.size(); i++)
            if (points[i][0] <= points[i - 1][0]) {
                points.clear();
                break;
            }
    }
    if (points.empty())
        points = {V2{0, 0}, V2{0.02, 0.015}, V2{0.08, 0.085}, V2{0.18, 0.225}, V2{0.35, 0.45}, V2{0.6, 0.73}, V2{0.8, 0.9}, V2{1, 1}};

    std::vector<quint8> table(kToneSize);
    size_t k = 1;
    for (int i = 0; i < kToneSize; i++) {
        const double x = std::min(i * gain / (kToneSize - 1), 1.0);
        while (k + 1 < points.size() && points[k][0] < x) k++;
        const V2 &a = points[k - 1], &b = points[k];
        const double y = std::clamp(a[1] + (b[1] - a[1]) * std::clamp((x - a[0]) / (b[0] - a[0]), 0.0, 1.0), 0.0, 1.0);
        const double shown = y <= 0.0031308 ? y * 12.92 : 1.055 * std::pow(y, 1 / 2.4) - 0.055;
        table[size_t(i)] = quint8(std::lround(shown * 255));
    }
    return table;
}
} // namespace

std::optional<DngPicture::Shot> DngPicture::shotBalance(const DngFile &file)
{
    const auto light = shotLight(file.raw, CameraMatrix(file.raw));
    if (!light)
        return std::nullopt;
    return Shot{1e6 / light->mired, light->duv * 3000};
}

// ---- Developing ------------------------------------------------------------------------------

QImage DngPicture::develop(int divisor, float stops, const WhiteBalance &balance) const
{
    const DngFile::Raw &raw = m_file.raw;
    const Recipe recipe = recipeFor(raw, balance);

    // Each stored value as light, black at 0 and white at 1, with its white balance. Light beyond what the
    // least sensitive colour could record is cut off, so that blown highlights are white, not magenta.
    const int levels = raw.compression == DngFile::Compression::LosslessJpeg ? 65536
                     : raw.compression == DngFile::Compression::LossyJpeg ? 4096 : 1 << raw.bits;
    std::vector<float> light[4];
    for (int i = 0; i < 4; i++) {
        const double black = raw.black[size_t(i)], range = std::max(raw.white - black, 1.0);
        light[i].resize(65536);
        for (int v = 0; v < levels; v++) {
            const double linear = raw.linearization.empty() ? v : raw.linearization[std::min(size_t(v), raw.linearization.size() - 1)];
            light[i][size_t(v)] = float(std::min((linear - black) / range * recipe.gain[size_t(raw.pattern[size_t(i)])], 1.0));
        }
    }
    const std::vector<quint8> tone = toneTable(raw.toneCurve, std::exp2(double(stops) + raw.baselineExposure));
    float m[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            m[r][c] = float(recipe.matrix[r][c]);
    const auto put = [&tone, &m](const float *rgb, uchar *out) {
        for (int c = 0; c < 3; c++) {
            const float v = m[c][0] * rgb[0] + m[c][1] * rgb[1] + m[c][2] * rgb[2];
            out[c] = tone[size_t(std::min(std::max(v, 0.0f), 1.0f) * float(kToneSize - 1) + 0.5f)];
        }
        out[3] = 255;
    };

    const int w = m_file.width / divisor, h = m_file.height / divisor;
    QImage image(w, h, QImage::Format_RGBX8888);
    if (image.isNull())
        return {};
    uchar *bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    const auto rowAt = [&](int y) { return m_samples.get() + size_t(raw.cropY + y) * size_t(raw.width) + raw.cropX; };
    constexpr int kBand = 32;

    if (divisor > 1) {
        // Each pixel is the average of whole 2 × 2 groups, which hold every colour: no guessing needed.
        const int groups = divisor / 2;
        float share[3] = {};
        for (int colour : raw.pattern) share[colour] += float(groups * groups);
        for (float &s : share) s = s > 0 ? 1 / s : 0;
        dngParallel((h + kBand - 1) / kBand, [&](int band) {
            std::vector<float> sums(size_t(w) * 3);
            for (int y = band * kBand; y < std::min(h, (band + 1) * kBand); y++) {
                std::fill(sums.begin(), sums.end(), 0.0f);
                for (int r = 0; r < divisor; r++) {
                    const quint16 *p = rowAt(y * divisor + r);
                    const float *even = light[r % 2 * 2].data(), *odd = light[r % 2 * 2 + 1].data();
                    const int evenColour = raw.pattern[size_t(r % 2 * 2)], oddColour = raw.pattern[size_t(r % 2 * 2 + 1)];
                    float *sum = sums.data();
                    for (int x = 0; x < w; x++, sum += 3)
                        for (int g = 0; g < groups; g++, p += 2) {
                            sum[evenColour] += even[p[0]];
                            sum[oddColour] += odd[p[1]];
                        }
                }
                uchar *out = bits + y * stride;
                float *sum = sums.data();
                for (int x = 0; x < w; x++, sum += 3, out += 4) {
                    for (int c = 0; c < 3; c++) sum[c] *= share[c];
                    put(sum, out);
                }
            }
        });
        return image;
    }

    // Full size: each pixel's two missing colours are worked out from its neighbours (Malvar, He and Cutler 2004).
    dngParallel((h + kBand - 1) / kBand, [&](int band) {
        const int first = band * kBand, last = std::min(h, first + kBand);
        const int pitch = w + 4;
        std::vector<float> plane(size_t(pitch) * size_t(last - first + 4));
        const auto mirrored = [](int i, int n) { return i < 0 ? -i : i >= n ? 2 * (n - 1) - i : i; };   // keeps the pattern
        for (int y = first - 2; y < last + 2; y++) {
            const int from = mirrored(y, h);
            const quint16 *p = rowAt(from);
            float *out = plane.data() + size_t(y - first + 2) * size_t(pitch);
            const float *table[2] = {light[from % 2 * 2].data(), light[from % 2 * 2 + 1].data()};
            for (int x = -2; x < w + 2; x++) {
                const int at = mirrored(x, w);
                *out++ = table[at % 2][p[at]];
            }
        }
        for (int y = first; y < last; y++) {
            const float *p = plane.data() + size_t(y - first + 2) * size_t(pitch) + 2;
            const int s = pitch;
            uchar *out = bits + y * stride;
            for (int x = 0; x < w; x++, p++, out += 4) {
                const int here = raw.pattern[size_t(y % 2 * 2 + x % 2)];
                const float cross = p[-1] + p[1] + p[-s] + p[s], diagonals = p[-s - 1] + p[-s + 1] + p[s - 1] + p[s + 1];
                const float across = p[-2] + p[2], along = p[-2 * s] + p[2 * s];
                float rgb[3];
                rgb[here] = p[0];
                if (here != 1) {
                    rgb[1] = (4 * p[0] + 2 * cross - across - along) / 8;
                    rgb[2 - here] = (6 * p[0] + 2 * diagonals - 1.5f * (across + along)) / 8;
                } else {
                    const int beside = raw.pattern[size_t(y % 2 * 2 + 1 - x % 2)];
                    rgb[beside] = (5 * p[0] + 4 * (p[-1] + p[1]) - diagonals - across + 0.5f * along) / 8;
                    rgb[2 - beside] = (5 * p[0] + 4 * (p[-s] + p[s]) - diagonals - along + 0.5f * across) / 8;
                }
                for (float &c : rgb) c = std::min(std::max(c, 0.0f), 1.0f);
                put(rgb, out);
            }
        }
    });
    return image;
}
