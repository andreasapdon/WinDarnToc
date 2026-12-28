#include "ClipFolder.h"

#include "Clip.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>

#include <windows.h>
#include <shlwapi.h>

namespace {
/// Explorer's order: numbers in names count as numbers, so clip 9 comes before clip 10.
bool isBefore(const QString &a, const QString &b)
{
    const int order = StrCmpLogicalW(reinterpret_cast<LPCWSTR>(a.utf16()), reinterpret_cast<LPCWSTR>(b.utf16()));
    return order != 0 ? order < 0 : a < b;   // names differing only in a way that order ignores
}

QString nameOf(const QString &path) { return QFileInfo(path).fileName(); }
}

std::optional<ClipFolder> ClipFolder::containing(const QString &path)
{
    const QDir dir = QFileInfo(path).absoluteDir();
    if (!dir.exists() || !dir.isReadable())
        return std::nullopt;

    QStringList names;
    for (const QString &name : dir.entryList(QDir::Files, QDir::NoSort)) {   // hidden files are left out
        const bool macLeftover = name.startsWith(QLatin1Char('.'));          // "._" files macOS leaves on exFAT cards
        // An export still being written, or left by a crash.
        const bool partial = QFileInfo(QFileInfo(name).completeBaseName()).suffix().compare(QLatin1String("partial"), Qt::CaseInsensitive) == 0;
        if (Clip::canOpen(name) && !macLeftover && !partial)
            names << name;
    }
    std::sort(names.begin(), names.end(), isBefore);

    ClipFolder folder;
    for (const QString &name : names)
        folder.m_clips << dir.absoluteFilePath(name);
    return folder;
}

QStringList ClipFolder::clipsFrom(const QString &path, bool forward) const
{
    const QString name = nameOf(path);
    QStringList found;
    for (const QString &clip : m_clips) {
        const QString other = nameOf(clip);
        if (other.compare(name, Qt::CaseInsensitive) == 0)
            continue;
        if (forward && isBefore(name, other))
            found.append(clip);
        else if (!forward && isBefore(other, name))
            found.prepend(clip);
    }
    return found;
}

int ClipFolder::position(const QString &path) const
{
    const QString name = nameOf(path);
    for (int i = 0; i < m_clips.size(); i++)
        if (nameOf(m_clips[i]).compare(name, Qt::CaseInsensitive) == 0)
            return i + 1;
    return 0;
}
