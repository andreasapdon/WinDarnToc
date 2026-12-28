#pragma once

// The clips in one folder, in Explorer's name order, for stepping to the next or previous one.
// Port of the Mac ClipFolder.

#include <QStringList>

struct ClipFolder
{
    QStringList clips;   // full paths

    /// Lists the folder afresh, so clips copied in since the last step are found. Can be slow on a
    /// network drive: call off the GUI thread. False if the folder can't be read.
    static bool containing(const QString &path, ClipFolder *out);

    /// The clips after `path`, nearest first, or those before it. Goes by name order, so it still works
    /// if `path` itself has since been renamed or deleted.
    QStringList from(const QString &path, bool forward) const;

    /// 1-based place of `path` in the folder, or 0.
    int position(const QString &path) const;
};
