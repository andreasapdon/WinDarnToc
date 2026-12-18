#pragma once

// Saved In/Out ranges from any clip, persisted between launches. Port of the Mac ExportQueue.swift.

#include <QList>
#include <QString>
#include <QUuid>

struct QueueItem
{
    QUuid id = QUuid::createUuid();
    QString sourcePath;
    qint64 sourceFrameCount = 0;
    double frameRate = 0;
    int inFrame = 0;
    int outFrame = 0;
    QString label;
    QString inTimecode;
    QString outTimecode;
    bool exported = false;

    QString sourceName() const;
    int frameCount() const { return outFrame - inFrame + 1; }
    QString durationText() const;
    /// Estimated size of the trimmed file.
    qint64 expectedBytes() const;
};

namespace QueueStore {
QList<QueueItem> load();
void save(const QList<QueueItem> &items);
}

/// Frame count → "01:33:06:15" (hh:mm:ss:ff).
QString durationTimecode(int frames, double fps);
/// A label made safe as a Windows file name (no \ / : * ? " < > |, no trailing dots or spaces).
QString safeFileName(const QString &label);
