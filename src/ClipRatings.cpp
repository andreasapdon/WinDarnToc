#include "ClipRatings.h"

#include "Log.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringList>

namespace {
QString tr(const char *text) { return QCoreApplication::translate("ClipRatings", text); }

QString ratingsFile()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(dir);
    return QDir(dir).filePath(QStringLiteral("ratings.json"));
}
}

QString ClipRating::starsText() const
{
    return QString(stars, QChar(0x2605)) + QString(kMaxStars - stars, QChar(0x2606));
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
    if (!file.exists()) {
        m_loaded = true;
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        Log::error(QStringLiteral("Couldn't open the saved ratings: %1").arg(file.errorString()));
        return;
    }
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse);
    file.close();
    m_loaded = true;
    if (!document.isObject()) {
        // Put it aside rather than write over it with the next rating.
        Log::error(QStringLiteral("Couldn't read the saved ratings: %1").arg(parse.errorString()));
        const QString aside = QFileInfo(file).dir().filePath(
            QStringLiteral("ratings unreadable %1.json").arg(QDateTime::currentSecsSinceEpoch()));
        m_loaded = file.rename(aside);
        return;
    }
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
    const QFileInfo info(path);
    return info.exists() ? QStringLiteral("%1/%2").arg(info.size()).arg(info.fileName()) : QString();
}

bool RatingLibrary::set(const ClipRating &rating, const QString &key, QString *error)
{
    if (!m_loaded)
        load();
    const auto failed = [error](const QString &reason) {
        Log::error(QStringLiteral("Couldn't save the ratings: %1").arg(reason));
        *error = tr("Couldn't save the marks and stars (%1).").arg(reason);
        return false;
    };
    if (!m_loaded)
        return failed(QStringLiteral("ratings.json"));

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
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(all).toJson()) < 0 || !file.commit())
        return failed(file.errorString());
    return true;
}

QString RatingLibrary::csv(const QList<std::pair<QString, QString>> &clips) const
{
    const auto line = [](QStringList fields) {
        for (QString &field : fields)
            field = QLatin1Char('"') + field.replace(QLatin1Char('"'), QLatin1String("\"\"")) + QLatin1Char('"');
        return fields.join(QLatin1Char(',')) + QStringLiteral("\r\n");
    };
    QString rows;
    for (const auto &[name, key] : clips) {
        const ClipRating r = rating(key);
        if (!r.isEmpty())
            rows += line({name, r.markText(), r.stars > 0 ? QString::number(r.stars) : QString()});
    }
    return rows.isEmpty() ? rows : line({tr("Clip"), tr("Mark"), tr("Stars")}) + rows;
}
