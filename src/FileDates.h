#pragma once

// Cameras with a wrongly set clock can give clips a file date in the future. DarnToc only ever
// changes the file system dates (Created / Modified), never the clip's contents, so the timecode and
// metadata inside the clip stay exactly as recorded. A CinemaDNG clip is a folder: its dates are its first
// frame's, and changing them changes every frame, its sound and the folder. Port of the Mac FileDates.swift.

#include <QDateTime>
#include <QDialog>
#include <QString>

class QCheckBox;
class QDateTimeEdit;

namespace FileDates {
/// Allow for small clock differences between the camera, card reader and this PC.
constexpr int toleranceSeconds = 60;

struct Dates { QDateTime created; QDateTime modified; };
Dates read(const QString &path);
/// Sets one file's dates; an invalid one is left alone.
bool set(const QString &path, const Dates &dates, QString *error);
/// The latest of the file's dates if it's ahead of this PC's clock, otherwise invalid.
QDateTime futureDate(const QString &path);
/// Replaces only the dates that are in the future (a correct Created date is kept), keeping
/// Created no later than Modified. Returns false and sets `error` on failure.
bool correct(const QString &path, const QDateTime &date, QString *error);
/// Gives a newly exported trim both dates set to `date`.
bool stamp(const QString &path, const QDateTime &date, QString *error);
}

/// Corrected dates chosen for source clips, applied to trims exported from them. Kept between launches.
namespace FileDateFixes {
QDateTime date(const QString &sourcePath);
void remember(const QDateTime &date, const QString &sourcePath);
}

/// Asks whether to correct a future file date, and to what.
class FileDateDialog : public QDialog
{
    Q_OBJECT
public:
    FileDateDialog(const QString &fileName, const QDateTime &fileDate, QWidget *parent);
    QDateTime date() const;
    bool fixOriginal() const;
    bool fixTrims() const;

private:
    QDateTimeEdit *m_edit;
    QCheckBox *m_original;
    QCheckBox *m_trims;
};
