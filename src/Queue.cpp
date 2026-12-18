#include "Queue.h"

#include "Exporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <cmath>

QString QueueItem::sourceName() const { return QFileInfo(sourcePath).fileName(); }
QString QueueItem::durationText() const { return durationTimecode(frameCount(), frameRate); }
qint64 QueueItem::expectedBytes() const { return Exporter::expectedBytes(sourcePath, frameCount(), sourceFrameCount); }

QString durationTimecode(int frames, double fps)
{
    if (fps <= 0)
        return QStringLiteral("%1 fr").arg(frames);
    const int rate = std::max(int(std::lround(fps)), 1);
    const int total = frames / rate;
    return QStringLiteral("%1:%2:%3:%4").arg(total / 3600, 2, 10, QLatin1Char('0'))
        .arg(total / 60 % 60, 2, 10, QLatin1Char('0')).arg(total % 60, 2, 10, QLatin1Char('0'))
        .arg(frames % rate, 2, 10, QLatin1Char('0'));
}

QString safeFileName(const QString &label)
{
    QString cleaned;
    for (const QChar c : label)
        cleaned += (QStringLiteral("\\/:*?\"<>|").contains(c) || c.unicode() < 32) ? QLatin1Char('-') : c;
    cleaned = cleaned.trimmed();
    while (cleaned.endsWith(QLatin1Char('.')) || cleaned.endsWith(QLatin1Char(' ')))
        cleaned.chop(1);
    return cleaned.isEmpty() ? QStringLiteral("trim") : cleaned;
}

namespace {
QString queueFile()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(dir);
    return QDir(dir).filePath(QStringLiteral("queue.json"));
}
}

QList<QueueItem> QueueStore::load()
{
    QFile file(queueFile());
    QList<QueueItem> items;
    if (!file.open(QIODevice::ReadOnly))
        return items;
    const QJsonArray array = QJsonDocument::fromJson(file.readAll()).array();
    for (const QJsonValue &v : array) {
        const QJsonObject o = v.toObject();
        QueueItem item;
        item.id = QUuid::fromString(o.value(QStringLiteral("id")).toString());
        if (item.id.isNull())
            item.id = QUuid::createUuid();
        item.sourcePath = o.value(QStringLiteral("sourcePath")).toString();
        item.sourceFrameCount = qint64(o.value(QStringLiteral("sourceFrameCount")).toDouble());
        item.frameRate = o.value(QStringLiteral("frameRate")).toDouble();
        item.inFrame = o.value(QStringLiteral("inFrame")).toInt();
        item.outFrame = o.value(QStringLiteral("outFrame")).toInt();
        item.label = o.value(QStringLiteral("label")).toString();
        item.inTimecode = o.value(QStringLiteral("inTimecode")).toString();
        item.outTimecode = o.value(QStringLiteral("outTimecode")).toString();
        item.exported = o.value(QStringLiteral("exported")).toBool();
        if (!item.sourcePath.isEmpty())
            items << item;
    }
    return items;
}

void QueueStore::save(const QList<QueueItem> &items)
{
    QJsonArray array;
    for (const QueueItem &item : items) {
        array.append(QJsonObject{
            {QStringLiteral("id"), item.id.toString(QUuid::WithoutBraces)},
            {QStringLiteral("sourcePath"), item.sourcePath},
            {QStringLiteral("sourceFrameCount"), double(item.sourceFrameCount)},
            {QStringLiteral("frameRate"), item.frameRate},
            {QStringLiteral("inFrame"), item.inFrame},
            {QStringLiteral("outFrame"), item.outFrame},
            {QStringLiteral("label"), item.label},
            {QStringLiteral("inTimecode"), item.inTimecode},
            {QStringLiteral("outTimecode"), item.outTimecode},
            {QStringLiteral("exported"), item.exported},
        });
    }
    QSaveFile file(queueFile());
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(array).toJson());
        file.commit();
    }
}
