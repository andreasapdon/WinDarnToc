#include "cinemadng/WavFile.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QList>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

quint64 number(const QByteArray &b, qsizetype at, int size)
{
    quint64 value = 0;
    for (int i = size - 1; i >= 0; i--)
        value = value << 8 | quint8(b[at + i]);
    return value;
}

QByteArray bytes(quint64 n, int size)
{
    QByteArray out;
    for (int i = 0; i < size; i++)
        out += char(n >> (8 * i) & 0xFF);
    return out;
}

struct Chunk { QByteArray id, body; };

/// The chunks of a RIFF or RF64 WAV.
struct Layout
{
    QByteArray format;
    int rate = 0, block = 0;
    qint64 dataOffset = -1, dataSize = 0;
    QList<Chunk> before, after;   // those to carry over, either side of the sound

    bool read(QFile &file)
    {
        const qint64 fileSize = file.size();
        const QByteArray head = at(file, 0, 12);
        if (head.size() != 12 || (!head.startsWith("RIFF") && !head.startsWith("RF64") && !head.startsWith("BW64")) || head.mid(8) != "WAVE")
            return false;
        // These describe the whole file's length or positions in it.
        static const QList<QByteArray> dropped{"ds64", "JUNK", "junk", "PAD ", "FLLR", "fact", "cue ", "plst", "levl", "smpl"};
        quint64 longDataSize = 0;
        for (qint64 offset = 12; offset + 8 <= fileSize;) {
            const QByteArray h = at(file, offset, 8);
            if (h.size() != 8)
                return false;
            const QByteArray id = h.left(4);
            quint64 size = number(h, 4, 4);
            const qint64 body = offset + 8, left = fileSize - body;
            if (id == "data") {
                if (size == 0xFFFFFFFF && longDataSize > 0)
                    size = longDataSize;
                // A recording that was cut off can claim more, or nothing at all.
                if (size == 0 || size > quint64(left))
                    size = quint64(left);
                dataOffset = body;
                dataSize = qint64(size);
            } else if (size > quint64(left)) {
                break;
            } else if (id == "ds64" && size >= 16) {
                longDataSize = number(at(file, body, 16).leftJustified(16, 0), 8, 8);
            } else if (!dropped.contains(id) && size <= 64u << 20) {
                const QByteArray content = at(file, body, qint64(size));
                if (content.size() != qsizetype(size))
                    return false;
                if (id == "fmt ") {
                    if (content.size() < 16)
                        return false;
                    format = content;
                    rate = int(std::min<quint64>(number(content, 4, 4), 10'000'000));
                    block = int(number(content, 12, 2));
                }
                (dataOffset < 0 ? before : after).append({id, content});
            }
            offset = body + qint64(size) + qint64(size % 2);
        }
        return dataOffset >= 0 && rate > 0 && block > 0;
    }

private:
    static QByteArray at(QFile &file, qint64 offset, qint64 count) { return file.seek(offset) ? file.read(count) : QByteArray(); }
};

/// iXML repeats the start time, as the high and low halves of a 64-bit number.
QByteArray movedXml(QByteArray text, quint64 samples)
{
    struct Field { qsizetype at = -1, length = 0; quint64 value = 0; };
    const auto field = [&text](const QByteArray &name) {
        Field f;
        const qsizetype open = text.indexOf("<" + name + ">");
        if (open < 0)
            return f;
        const qsizetype from = open + name.size() + 2, to = text.indexOf("</" + name + ">", from);
        bool ok = false;
        const quint64 value = to < 0 ? 0 : text.mid(from, to - from).trimmed().toULongLong(&ok);
        if (ok && value <= 0xFFFFFFFF)
            f = {from, to - from, value};
        return f;
    };
    const QByteArray low = "TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_LO", high = "TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_HI";
    const Field l = field(low);
    if (l.at < 0 || field(high).at < 0)
        return text;
    const quint64 time = (field(high).value << 32 | l.value) + samples;
    text.replace(l.at, l.length, QByteArray::number(time & 0xFFFFFFFF));
    const Field h = field(high);   // it may have moved
    text.replace(h.at, h.length, QByteArray::number(time >> 32));
    return text;
}

QByteArray movedChunks(const QList<Chunk> &chunks, quint64 samples)
{
    QByteArray out;
    for (const Chunk &chunk : chunks) {
        QByteArray body = chunk.body;
        if (chunk.id == "bext" && body.size() >= 346)
            body.replace(338, 8, bytes(number(body, 338, 8) + samples, 8));   // TimeReference
        else if (chunk.id == "iXML")
            body = movedXml(body, samples);
        out += chunk.id + bytes(quint64(body.size()), 4) + body;
        if (body.size() % 2)
            out += '\0';
    }
    return out;
}

} // namespace

std::unique_ptr<WavFile> WavFile::open(const QString &path)
{
    auto wav = std::make_unique<WavFile>();
    wav->m_file.setFileName(path);
    Layout layout;
    if (!wav->m_file.open(QIODevice::ReadOnly) || !layout.read(wav->m_file))
        return nullptr;
    int kind = int(number(layout.format, 0, 2));
    if (kind == 0xFFFE && layout.format.size() >= 26)   // extensible: the real one is in its sub-format
        kind = int(number(layout.format, 24, 2));
    wav->sampleRate = layout.rate;
    wav->channels = int(number(layout.format, 2, 2));
    wav->bitDepth = int(number(layout.format, 14, 2));
    wav->m_block = layout.block;
    wav->m_isFloat = kind == 3;
    const int depth = wav->bitDepth;
    const bool known = kind == 1 ? depth == 8 || depth == 16 || depth == 24 || depth == 32 : kind == 3 && (depth == 32 || depth == 64);
    if (!known || wav->channels < 1 || wav->channels > 256 || wav->m_block != wav->channels * depth / 8)
        return nullptr;
    wav->m_dataOffset = layout.dataOffset;
    wav->sampleCount = layout.dataSize / layout.block;
    return wav;
}

std::vector<float> WavFile::read(qint64 start, qint64 count)
{
    count = std::min(count, sampleCount - start);
    if (start < 0 || count <= 0 || !m_file.seek(m_dataOffset + start * m_block))
        return {};
    const QByteArray raw = m_file.read(count * m_block);
    const int size = bitDepth / 8;
    std::vector<float> out(size_t(raw.size() / m_block) * size_t(channels));
    const auto *p = reinterpret_cast<const quint8 *>(raw.constData());
    for (float &sample : out) {
        if (m_isFloat && size == 4) {
            std::memcpy(&sample, p, 4);
        } else if (m_isFloat) {
            double d;
            std::memcpy(&d, p, 8);
            sample = float(d);
        } else if (size == 1) {
            sample = float(*p - 128) / 128;   // 8-bit is the one kind without a sign
        } else {
            quint32 v = 0;   // in the top bytes, so the sign is in the right place
            for (int i = 0; i < size; i++)
                v |= quint32(p[i]) << (8 * (4 - size + i));
            sample = float(double(qint32(v)) / 2147483648.0);
        }
        p += size;
    }
    return out;
}

bool WavFile::cut(const QString &source, const QString &destination, double fromSeconds, double toSeconds, qint64 *written, QString *error)
{
    QFile input(source), output(destination);
    Layout layout;
    const auto unreadable = [&] {
        *error = QCoreApplication::translate("DngClip", "the sound file %1 can't be read").arg(QFileInfo(source).fileName());
        return false;
    };
    const auto unwritten = [&] {
        *error = QStringLiteral("%1: %2").arg(QFileInfo(destination).fileName(), output.errorString());
        return false;
    };
    if (!input.open(QIODevice::ReadOnly) || !layout.read(input))
        return unreadable();

    const qint64 total = layout.dataSize / layout.block;
    const qint64 start = std::clamp<qint64>(std::llround(fromSeconds * layout.rate), 0, total);
    const qint64 end = std::clamp<qint64>(std::llround(toSeconds * layout.rate), start, total);
    const quint64 length = quint64(end - start) * quint64(layout.block), padding = length % 2;
    const QByteArray lead = movedChunks(layout.before, quint64(start)), tail = movedChunks(layout.after, quint64(start));

    quint64 riffSize = 4 + quint64(lead.size()) + 8 + length + padding + quint64(tail.size());
    const bool isLong = riffSize + 36 > 0xFFFFFFFE;
    if (isLong)
        riffSize += 36;
    QByteArray header = (isLong ? "RF64" + bytes(0xFFFFFFFF, 4) : "RIFF" + bytes(riffSize, 4)) + "WAVE";
    if (isLong)
        header += "ds64" + bytes(28, 4) + bytes(riffSize, 8) + bytes(length, 8) + bytes(quint64(end - start), 8) + bytes(0, 4);
    header += lead + "data" + bytes(isLong ? 0xFFFFFFFF : length, 4);

    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly) || output.write(header) != header.size())
        return unwritten();
    if (!input.seek(layout.dataOffset + start * layout.block))
        return unreadable();
    for (quint64 left = length; left > 0;) {
        const QByteArray piece = input.read(qint64(std::min<quint64>(left, 4u << 20)));
        if (piece.isEmpty())
            return unreadable();
        if (output.write(piece) != piece.size())
            return unwritten();
        left -= quint64(piece.size());
    }
    const QByteArray rest = QByteArray(qsizetype(padding), 0) + tail;
    if (output.write(rest) != rest.size() || !output.flush())
        return unwritten();
    *written = end - start;
    return true;
}
