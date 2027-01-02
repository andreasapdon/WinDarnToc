#pragma once

// The files of a CinemaDNG clip: a folder with one DNG per frame, numbered, and usually a WAV.
// Port of the Mac DNGSequence.

#include <QString>
#include <QStringList>

#include <optional>

struct DngSequence
{
    QString folder;
    /// Names of the frames from the first to the last. Empty where a number is missing.
    QStringList frames;
    QStringList sounds;
    /// The DNG files' total size.
    qint64 bytes = 0;

    int missing() const { return int(frames.count(QString())); }
    QString pathOf(const QString &name) const;

    static std::optional<DngSequence> open(const QString &folder, QString *error = nullptr);

    /// True if it's a folder with a DNG in it. Stops at the first one, as a card can hold very many.
    static bool isClip(const QString &folder);
    /// Size of a clip's frames, remembered because the export queue asks often.
    static qint64 size(const QString &folder);
};
