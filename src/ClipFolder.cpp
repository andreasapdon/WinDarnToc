#include "ClipFolder.h"

#include "Clip.h"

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
    for (const QFileInfo &file : folder.entryInfoList(QDir::Files, QDir::NoSort)) {   // leaves out hidden files
        if (Clip::canOpen(file.filePath())
            && !file.fileName().startsWith(QLatin1String("._"))   // what macOS leaves on exFAT cards
            // An export still being written, or left by a crash.
            && QFileInfo(file.completeBaseName()).suffix().compare(QLatin1String("partial"), Qt::CaseInsensitive) != 0)
            out->clips << file.absoluteFilePath();
    }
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
