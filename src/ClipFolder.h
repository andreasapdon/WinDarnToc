#pragma once

// The clips in one folder, in Explorer's name order, for stepping to the next or previous one.
// Port of the Mac ClipFolder.

#include <QString>
#include <QStringList>

#include <optional>

class ClipFolder
{
public:
    /// Lists the folder afresh, so clips copied in since the last step are found. Can be slow on a
    /// network drive: call off the GUI thread. Nothing if the folder can't be read.
    static std::optional<ClipFolder> containing(const QString &path);

    /// Full paths.
    const QStringList &clips() const { return m_clips; }

    /// The clips after `path`, nearest first, or those before it. Goes by name order, so it still works
    /// if `path` itself has since been renamed or deleted.
    QStringList clipsFrom(const QString &path, bool forward) const;

    /// 1-based place of `path` in the folder, or 0.
    int position(const QString &path) const;

private:
    QStringList m_clips;
};
