#include "LutCube.h"

#include <QByteArrayView>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <thread>

namespace {

bool isSpace(char c) { return c == ' ' || c == '\t'; }

/// The next word of [p, end), moving p past it. Empty at the end of the line.
QByteArrayView nextWord(const char *&p, const char *end)
{
    while (p < end && isSpace(*p))
        p++;
    const char *start = p;
    while (p < end && !isSpace(*p))
        p++;
    return QByteArrayView(start, p - start);
}

bool toFloat(QByteArrayView word, float *out)
{
    const char *first = word.data(), *last = first + word.size();
    if (first < last && *first == '+')
        first++;
    const auto [end, code] = std::from_chars(first, last, *out);
    return code == std::errc() && end == last && std::isfinite(*out);
}

LutCube build(const std::function<LutCube::Rgb(LutCube::Rgb)> &transform)
{
    LutCube cube;
    const int n = LutCube::kRebuiltSize;
    cube.size = n;
    cube.values.reserve(size_t(n) * n * n * 3);
    const float step = 1.0f / float(n - 1);
    for (int b = 0; b < n; b++)
        for (int g = 0; g < n; g++)
            for (int r = 0; r < n; r++)
                for (float v : transform({r * step, g * step, b * step}))
                    cube.values.push_back(v);
    return cube;
}

} // namespace

std::shared_ptr<const LutCube> LutCube::load(const QString &path, QString *error)
{
    const auto bad = [&]() -> std::shared_ptr<const LutCube> {
        if (error)
            *error = QCoreApplication::translate("LutCube", "“%1” isn't a LUT DarnToc can read.").arg(QFileInfo(path).fileName());
        return nullptr;
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() >= 200'000'000)
        return bad();
    const QByteArray data = file.readAll();

    int size1D = 0, size3D = 0;
    Rgb low{0, 0, 0}, high{1, 1, 1};
    float low1D = 0, high1D = 1, low3D = 0, high3D = 1;
    std::vector<float> numbers;

    const char *p = data.constData(), *const end = p + data.size();
    if (data.startsWith("\xEF\xBB\xBF"))
        p += 3;
    while (p < end) {
        const char *lineEnd = std::find_if(p, end, [](char c) { return c == '\n' || c == '\r'; });
        const char *q = p;
        p = lineEnd < end ? lineEnd + 1 : end;

        const QByteArrayView first = nextWord(q, lineEnd);
        if (first.isEmpty() || first[0] == '#')
            continue;
        const char c = first[0];
        if (c == '-' || c == '+' || c == '.' || (c >= '0' && c <= '9')) {
            QByteArrayView word = first;
            for (int i = 0; i < 3; i++) {
                float v = 0;
                if (!toFloat(word, &v))
                    return bad();
                numbers.push_back(v);
                word = nextWord(q, lineEnd);
            }
            continue;
        }
        std::vector<float> args;
        for (QByteArrayView word = nextWord(q, lineEnd); !word.isEmpty(); word = nextWord(q, lineEnd))
            if (float v = 0; toFloat(word, &v))
                args.push_back(v);
        if (first == "LUT_1D_SIZE") {
            if (args.empty() || args[0] < 2 || args[0] > 65536)
                return bad();
            size1D = int(args[0]);
        } else if (first == "LUT_3D_SIZE") {
            if (args.empty() || args[0] < 2 || args[0] > kMaxSize)
                return bad();
            size3D = int(args[0]);
        } else if (first == "DOMAIN_MIN" && args.size() == 3) {
            low = {args[0], args[1], args[2]};
        } else if (first == "DOMAIN_MAX" && args.size() == 3) {
            high = {args[0], args[1], args[2]};
        } else if (first == "LUT_1D_INPUT_RANGE" && args.size() == 2) {
            low1D = args[0];
            high1D = args[1];
        } else if (first == "LUT_3D_INPUT_RANGE" && args.size() == 2) {
            low3D = args[0];
            high3D = args[1];
        }   // TITLE and anything unknown: ignored
    }

    if ((size1D == 0 && size3D == 0)
        || numbers.size() != (size_t(size1D) + size_t(size3D) * size3D * size3D) * 3
        || low[0] >= high[0] || low[1] >= high[1] || low[2] >= high[2] || low1D >= high1D || low3D >= high3D)
        return bad();

    LutCube table;
    if (size3D > 0) {
        table.size = size3D;
        table.values.assign(numbers.begin() + size1D * 3, numbers.end());
    }
    if (size1D == 0 && low == Rgb{0, 0, 0} && high == Rgb{1, 1, 1} && low3D == 0 && high3D == 1)
        return std::make_shared<const LutCube>(std::move(table));

    return std::make_shared<const LutCube>(build([&](Rgb p) {
        for (int c = 0; c < 3; c++) {
            p[c] = (p[c] - low[c]) / (high[c] - low[c]);
            if (size1D > 0) {
                const float x = std::clamp((p[c] - low1D) / (high1D - low1D), 0.0f, 1.0f) * float(size1D - 1);
                const int i = std::min(int(x), size1D - 2);
                const float t = x - float(i);
                p[c] = numbers[size_t(i) * 3 + c] * (1 - t) + numbers[size_t(i + 1) * 3 + c] * t;
            }
            if (size3D > 0)
                p[c] = (p[c] - low3D) / (high3D - low3D);
        }
        return size3D > 0 ? table.value(p) : p;
    }));
}

LutCube::Rgb LutCube::value(const Rgb &rgb) const
{
    int cell[3];
    float t[3];
    for (int c = 0; c < 3; c++) {
        const float x = std::clamp(rgb[c], 0.0f, 1.0f) * float(size - 1);
        cell[c] = std::min(int(x), size - 2);
        t[c] = x - float(cell[c]);
    }
    const size_t dg = size_t(size) * 3, db = dg * size_t(size);
    const float *e = values.data() + size_t(cell[2]) * db + size_t(cell[1]) * dg + size_t(cell[0]) * 3;
    Rgb out;
    for (int c = 0; c < 3; c++, e++) {
        const float a = e[0] + (e[3] - e[0]) * t[0];
        const float b = e[dg] + (e[dg + 3] - e[dg]) * t[0];
        const float f = e[db] + (e[db + 3] - e[db]) * t[0];
        const float g = e[db + dg] + (e[db + dg + 3] - e[db + dg]) * t[0];
        const float near_ = a + (b - a) * t[1], far_ = f + (g - f) * t[1];
        out[c] = near_ + (far_ - near_) * t[2];
    }
    return out;
}

std::vector<float> LutCube::brawValues() const
{
    std::vector<float> out;
    out.reserve(values.size());
    for (int r = 0; r < size; r++)
        for (int g = 0; g < size; g++)
            for (int b = 0; b < size; b++) {
                const size_t i = ((size_t(b) * size + g) * size + r) * 3;
                out.insert(out.end(), {values[i], values[i + 1], values[i + 2]});
            }
    return out;
}

static quint32 bitsOf(float v)
{
    quint32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    return bits;
}

void LightMatrix::prepare()
{
    const quint32 first = bitsOf(kLow) >> kShift, last = bitsOf(kHigh) >> kShift;
    m_encoded.resize(last - first);
    for (quint32 i = first; i < last; i++) {
        const quint32 bits = (i << kShift) | (1u << (kShift - 1));   // the middle of the slot
        float v;
        std::memcpy(&v, &bits, sizeof v);
        m_encoded[i - first] = encode(v);
    }
}

float LightMatrix::encoded(float v) const
{
    // Below the table is near black (or, after the matrix, less than nothing). Above it is far past white.
    if (!(v >= kLow && v < kHigh))
        return encode(v);
    return m_encoded[(bitsOf(v) >> kShift) - (bitsOf(kLow) >> kShift)];
}

LutCube::Rgb LightMatrix::apply(const LutCube::Rgb &light) const
{
    LutCube::Rgb out;
    for (int c = 0; c < 3; c++)
        out[c] = encoded(rows[c][0] * light[0] + rows[c][1] * light[1] + rows[c][2] * light[2]);
    return out;
}

QImage renderPreview(const QImage &source, const std::vector<float> &table, const LightMatrix *light, const LutCube *lut)
{
    QImage out(source.size(), QImage::Format_RGBA8888);
    if (out.isNull())
        return out;
    const auto toByte = [](float v) { return uchar(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };

    const int width = source.width(), height = source.height();
    uchar *const bits = out.bits();   // once, before the threads start: it may detach
    const qsizetype stride = out.bytesPerLine();
    const auto rows = [&](int from, int to) {
        for (int y = from; y < to; y++) {
            const auto *in = reinterpret_cast<const quint16 *>(source.constScanLine(y));
            uchar *px = bits + y * stride;
            for (int x = 0; x < width; x++, in += 4, px += 4) {
                LutCube::Rgb v{table[in[0]], table[in[1]], table[in[2]]};
                if (light)
                    v = light->apply(v);
                if (lut)
                    v = lut->value(v);
                px[0] = toByte(v[0]);
                px[1] = toByte(v[1]);
                px[2] = toByte(v[2]);
                px[3] = 255;
            }
        }
    };

    // Its own threads, not Qt's pool: frames are decoded on that, and waiting there could lock it up.
    const int count = width * height < 100'000 ? 1 : std::clamp(int(std::thread::hardware_concurrency()), 1, 8);
    std::vector<std::thread> threads;
    for (int i = 1; i < count; i++)
        threads.emplace_back(rows, height * i / count, height * (i + 1) / count);
    rows(0, height / count);
    for (std::thread &t : threads)
        t.join();
    return out;
}
