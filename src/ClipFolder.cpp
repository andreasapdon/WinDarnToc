#include "ClipFolder.h"

#include "Clip.h"
#include "cinemadng/DngSequence.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>

#include <windows.h>
#include <shlwapi.h>

namespace {
QString nameOf(const QString &path) { return QFileInfo(path).fileName(); }
bool sameName(const QString &a, const QString &b) { return a.compare(b, Qt::CaseInsensitive) == 0; }

bool isBefore(const QString &a, const QString &b)
{
    const int order = StrCmpLogicalW(reinterpret_cast<const wchar_t *>(a.utf16()), reinterpret_cast<const wchar_t *>(b.utf16()));
    return order != 0 ? order < 0 : a < b;   // names differing only in a way Explorer's order ignores
}
}

bool ClipFolder::containing(const QString &path, ClipFolder *out)
{
    const QDir folder = QFileInfo(path).absoluteDir();
    if (!folder.exists() || !folder.isReadable())
        return false;
    out->clips.clear();
    // An export still being written, or left by a crash: "name.partial.braw", or a folder "name.partial".
    const auto isPartial = [](const QString &name) { return name.endsWith(QLatin1String(".partial"), Qt::CaseInsensitive); };
    for (const QFileInfo &file : folder.entryInfoList(QDir::Files, QDir::NoSort)) {   // leaves out hidden files
        if (Clip::canOpen(file.filePath()) && file.suffix().compare(QLatin1String("dng"), Qt::CaseInsensitive) != 0   // a frame, not a clip
            && !file.fileName().startsWith(QLatin1String("._"))   // what macOS leaves on exFAT cards
            && !isPartial(file.completeBaseName()))
            out->clips << file.absoluteFilePath();
    }
    for (const QFileInfo &sub : folder.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::NoSort))
        if (!isPartial(sub.fileName()) && DngSequence::isClip(sub.filePath()))
            out->clips << sub.absoluteFilePath();
    std::sort(out->clips.begin(), out->clips.end(), [](const QString &a, const QString &b) { return isBefore(nameOf(a), nameOf(b)); });
    return true;
}

QStringList ClipFolder::from(const QString &path, bool forward) const
{
    const QString name = nameOf(path);
    QStringList found;
    for (const QString &clip : clips) {
        const QString other = nameOf(clip);
        if (!sameName(other, name) && isBefore(name, other) == forward)
            found << clip;
    }
    if (!forward)
        std::reverse(found.begin(), found.end());
    return found;
}

int ClipFolder::position(const QString &path) const
{
    for (int i = 0; i < clips.size(); i++)
        if (sameName(nameOf(clips[i]), nameOf(path)))
            return i + 1;
    return 0;
}
