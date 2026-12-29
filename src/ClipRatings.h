#pragma once

// Keep, discard and stars. Port of the Mac ClipRatings; the file has the same format.

#include <QHash>
#include <QList>
#include <QString>

#include <utility>

/// What the user thinks of a clip: keep or discard, and up to five stars. "Discard" is only a mark.
struct ClipRating
{
    enum class Mark { None, Keep, Discard };
    static constexpr int kMaxStars = 5;

    Mark mark = Mark::None;
    int stars = 0;

    bool isEmpty() const { return mark == Mark::None && stars == 0; }
    QString starsText() const { return QString(stars, QChar(0x2605)) + QString(kMaxStars - stars, QChar(0x2606)); }
    QString markText() const;
    /// "Keep  ·  ★★★☆☆", or whichever part is set.
    QString summary() const;
};

/// Ratings for every clip rated so far, kept in the app's data folder so nothing is written to cards.
/// A clip is known by its name and size, so its rating is still there after it's copied to another drive.
class RatingLibrary
{
public:
    RatingLibrary() { load(); }

    /// Reads the file's size: call off the GUI thread if the drive may be slow. Empty if there's no file.
    static QString key(const QString &path);

    ClipRating rating(const QString &key) const { return m_ratings.value(key); }
    /// False, with `error` set, if it can't be saved.
    bool set(const ClipRating &rating, const QString &key, QString *error);

    /// A spreadsheet (CSV) of the rated clips among `clips` (name, key), or empty if none are.
    QString csv(const QList<std::pair<QString, QString>> &clips) const;

private:
    void load();

    QHash<QString, ClipRating> m_ratings;
    bool m_loaded = false;   // false while saved ratings are there but can't be read: they mustn't be written over
    QString m_loadError;
};
