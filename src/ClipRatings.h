#pragma once

// Keep, discard and stars. Port of the Mac ClipRatings; ratings.json has the same layout on both.

#include <QHash>
#include <QList>
#include <QString>

#include <utility>

/// What the user thinks of a clip: keep or discard, and up to five stars. "Discard" is only a mark.
struct ClipRating
{
    enum class Mark { None, Keep, Discard };

    Mark mark = Mark::None;
    int stars = 0;
    static constexpr int kMaxStars = 5;

    bool isEmpty() const { return mark == Mark::None && stars == 0; }
    /// "★★★☆☆"
    QString starsText() const;
    QString markText() const;
    /// "Keep  ·  ★★★☆☆", or whichever part is set.
    QString summary() const;
};

/// Ratings for every clip rated so far, kept with DarnToc's own data so nothing is written to cards.
/// A clip is known by its name and size, so its rating is still there after it's copied to another drive.
class RatingLibrary
{
public:
    RatingLibrary() { load(); }

    /// Reads the file's size: call off the GUI thread if the drive may be slow. Empty if it can't be read.
    static QString key(const QString &path);

    ClipRating rating(const QString &key) const { return m_ratings.value(key); }
    /// False, with `error` set, if it couldn't be saved.
    bool set(const ClipRating &rating, const QString &key, QString *error);

    /// A spreadsheet (CSV) of the rated clips among `clips` (name and key), or empty if none are.
    QString csv(const QList<std::pair<QString, QString>> &clips) const;

private:
    void load();

    QHash<QString, ClipRating> m_ratings;
    bool m_loaded = false;   // false if the file is there but couldn't be opened: it mustn't be written over
};
