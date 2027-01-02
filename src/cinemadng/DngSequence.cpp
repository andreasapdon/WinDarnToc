#include "cinemadng/DngSequence.h"

#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHash>
#include <QSet>

#include <algorithm>
#include <mutex>

namespace {
QString tr(const char *text) { return QCoreApplication::translate("DngClip", text); }

std::mutex gSizesLock;
QHash<QString, qint64> gSizes;
}

QString DngSequence::pathOf(const QString &name) const { return QDir(folder).filePath(name); }

std::optional<DngSequence> DngSequence::open(const QString &folder, QString *error)
{
    const QString name = QFileInfo(folder).fileName();
    const auto refuse = [error](const QString &why) {
        if (error) *error = why;
        return std::nullopt;
    };
    DngSequence out;
    out.folder = folder;
    struct Frame { qint64 number; QString name; };
    QList<Frame> numbered;
    QSet<QString> prefixes;
    for (const QFileInfo &file : QDir(folder).entryInfoList(QDir::Files, QDir::NoSort)) {   // leaves out hidden files
        if (file.fileName().startsWith(QLatin1String("._")))   // what macOS leaves on exFAT cards
            continue;
        const QString suffix = file.suffix().toLower();
        if (suffix == QLatin1String("wav")) {
            out.sounds << file.fileName();
        } else if (suffix == QLatin1String("dng")) {
            const QString stem = file.completeBaseName();
            qsizetype digits = stem.size();
            while (digits > 0 && stem[digits - 1] >= QLatin1Char('0') && stem[digits - 1] <= QLatin1Char('9')) digits--;
            // A lone DNG needs no number.
            prefixes.insert(stem.left(digits));
            numbered.append({stem.mid(digits).right(18).toLongLong(), file.fileName()});
            out.bytes += file.size();
        }
    }
    if (numbered.isEmpty())
        return refuse(tr("There are no DNG files in %1.").arg(name));
    if (prefixes.size() != 1)
        return refuse(tr("%1 has more than one series of DNG files. Put each clip in a folder of its own.").arg(name));
    std::sort(numbered.begin(), numbered.end(), [](const Frame &a, const Frame &b) { return a.number < b.number; });
    const qint64 first = numbered.first().number, span = numbered.last().number - first + 1;
    const bool repeated = std::adjacent_find(numbered.cbegin(), numbered.cend(),
                                             [](const Frame &a, const Frame &b) { return a.number == b.number; }) != numbered.cend();
    // Numbers used twice, or mostly gaps: not the frames of one clip.
    if (repeated || span > numbered.size() * 4 + 100)
        return refuse(tr("The DNG files in %1 aren't numbered as one clip.").arg(name));
    out.frames.resize(span);
    for (const Frame &frame : std::as_const(numbered))
        out.frames[frame.number - first] = frame.name;
    QCollator order;
    order.setNumericMode(true);
    std::sort(out.sounds.begin(), out.sounds.end(), order);
    std::lock_guard<std::mutex> lock(gSizesLock);
    gSizes.insert(folder, out.bytes);
    return out;
}

bool DngSequence::isClip(const QString &folder)
{
    if (!QFileInfo(folder).isDir())
        return false;
    QDirIterator files(folder, {QStringLiteral("*.dng")}, QDir::Files);
    while (files.hasNext()) {
        files.next();
        if (!files.fileName().startsWith(QLatin1String("._")))
            return true;
    }
    return false;
}

qint64 DngSequence::size(const QString &folder)
{
    {
        std::lock_guard<std::mutex> lock(gSizesLock);
        if (const auto it = gSizes.constFind(folder); it != gSizes.constEnd())
            return *it;
    }
    const auto sequence = open(folder);
    return sequence ? sequence->bytes : 0;
}
