#include "ClipRatings.h"

#include "Log.h"
#include "cinemadng/DngSequence.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
QString tr(const char *text) { return QCoreApplication::translate("ClipRating", text); }

QString ratingsFile()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(dir);
    return QDir(dir).filePath(QStringLiteral("ratings.json"));
}
}

QString ClipRating::markText() const
{
    switch (mark) {
    case Mark::Keep:    return tr("Keep");
    case Mark::Discard: return tr("Discard");
    case Mark::None:    break;
    }
    return {};
}

QString ClipRating::summary() const
{
    QStringList parts;
    if (mark != Mark::None)
        parts << markText();
    if (stars > 0)
        parts << starsText();
    return parts.join(QStringLiteral("  ·  "));
}

void RatingLibrary::load()
{
    QFile file(ratingsFile());
    if (file.exists() && !file.open(QIODevice::ReadOnly)) {
        m_loadError = file.errorString();
        Log::error(QStringLiteral("Couldn't open the saved ratings: %1").arg(m_loadError));
        return;   // perhaps only locked for a moment: set() tries again
    }
    if (!file.isOpen()) {
        m_loaded = true;
        return;
    }
    QJsonParseError problem{0, QJsonParseError::NoError};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &problem);
    file.close();
    if (!document.isObject()) {
        // Put it aside rather than write over it with the next rating.
        Log::error(QStringLiteral("Couldn't read the saved ratings: %1").arg(problem.errorString()));
        m_loaded = file.rename(QFileInfo(file.fileName()).dir().filePath(
            QStringLiteral("ratings unreadable %1.json").arg(QDateTime::currentSecsSinceEpoch())));
        m_loadError = file.errorString();
        return;
    }
    m_loaded = true;
    const QJsonObject all = document.object();
    for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
        const QJsonObject o = it.value().toObject();
        const QString mark = o.value(QStringLiteral("mark")).toString();
        ClipRating rating;
        rating.mark = mark == QLatin1String("keep") ? ClipRating::Mark::Keep
                    : mark == QLatin1String("discard") ? ClipRating::Mark::Discard : ClipRating::Mark::None;
        rating.stars = qBound(0, o.value(QStringLiteral("stars")).toInt(), ClipRating::kMaxStars);
        if (!rating.isEmpty())
            m_ratings.insert(it.key(), rating);
    }
}

QString RatingLibrary::key(const QString &path)
{
    const QFileInfo file(path);
    return file.exists() ? QStringLiteral("%1/%2").arg(file.isDir() ? DngSequence::size(path) : file.size()).arg(file.fileName()) : QString();
}

bool RatingLibrary::set(const ClipRating &rating, const QString &key, QString *error)
{
    if (!m_loaded)
        load();
    if (!m_loaded) {
        *error = m_loadError;
        return false;
    }
    if (rating.isEmpty())
        m_ratings.remove(key);
    else
        m_ratings.insert(key, rating);

    QJsonObject all;
    for (auto it = m_ratings.constBegin(); it != m_ratings.constEnd(); ++it) {
        QJsonObject o{{QStringLiteral("stars"), it->stars}};
        if (it->mark != ClipRating::Mark::None)
            o.insert(QStringLiteral("mark"), it->mark == ClipRating::Mark::Keep ? QStringLiteral("keep") : QStringLiteral("discard"));
        all.insert(it.key(), o);
    }
    QSaveFile file(ratingsFile());
    const QByteArray data = QJsonDocument(all).toJson();
    if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit())
        return true;
    *error = file.errorString();
    return false;
}

QString RatingLibrary::csv(const QList<std::pair<QString, QString>> &clips) const
{
    const auto row = [](QStringList cells) {
        for (QString &cell : cells)
            cell = QLatin1Char('"') + cell.replace(QLatin1Char('"'), QLatin1String("\"\"")) + QLatin1Char('"');
        return cells.join(QLatin1Char(',')) + QStringLiteral("\r\n");
    };
    QString rows;
    for (const auto &[name, key] : clips)
        if (const ClipRating r = rating(key); !r.isEmpty())
            rows += row({name, r.markText(), r.stars > 0 ? QString::number(r.stars) : QString()});
    return rows.isEmpty() ? rows : row({tr("Clip"), tr("Mark"), tr("Stars")}) + rows;
}
