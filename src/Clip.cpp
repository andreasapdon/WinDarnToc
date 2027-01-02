#include "Clip.h"

#include "braw/BrawClip.h"
#include "cinemadng/DngClip.h"
#include "prores/ProResClip.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

ClipFormat Clip::formatOf(const QString &path)
{
    const QFileInfo info(path);
    const QString suffix = info.suffix().toLower();
    if (info.isDir() || (suffix != QLatin1String("braw") && suffix != QLatin1String("mov")))
        return ClipFormat::CinemaDng;   // also a folder whose drive isn't connected
    return suffix == QLatin1String("mov") ? ClipFormat::ProRes : ClipFormat::Braw;
}

QString Clip::clipPath(const QString &path)
{
    const QFileInfo info(path);
    if (!info.isDir() && info.suffix().compare(QLatin1String("dng"), Qt::CaseInsensitive) == 0)
        return info.absolutePath();
    return QDir::cleanPath(path);
}

QString Clip::fileName(const QString &name, ClipFormat format)
{
    switch (format) {
    case ClipFormat::Braw:      return name + QStringLiteral(".braw");
    case ClipFormat::ProRes:    return name + QStringLiteral(".mov");
    case ClipFormat::CinemaDng: break;
    }
    return name;
}

QString Clip::cameraName(const QString &make, const QString &model)
{
    // Some apps already start the model with the maker ("Apple" + "Apple iPhone 17 Pro", "Blackmagic
    // Design" + "Blackmagic Pocket…").
    const QString maker = make.simplified(), name = model.simplified();
    const auto firstWord = [](const QString &s) { return s.section(QLatin1Char(' '), 0, 0); };
    if (!maker.isEmpty() && firstWord(maker).compare(firstWord(name), Qt::CaseInsensitive) == 0)
        return name;
    return QStringList{maker, name}.join(QLatin1Char(' ')).trimmed();
}

bool Clip::canOpen(const QString &path)
{
    const QFileInfo info(path);
    if (info.isDir())
        return DngSequence::isClip(path);
    const QString suffix = info.suffix().toLower();
    return suffix == QLatin1String("braw") || suffix == QLatin1String("mov") || suffix == QLatin1String("dng");
}

QString Clip::openFilter()
{
    return QCoreApplication::translate("Clip", "Clips (*.braw *.mov *.dng);;Blackmagic RAW (*.braw);;ProRes (*.mov);;CinemaDNG (*.dng)");
}

std::shared_ptr<Clip> Clip::open(const QString &given, QString *error)
{
    const QString path = clipPath(given);
    if (QFileInfo(path).isDir())   // says what's wrong with a folder that isn't a clip
        return DngClip::openDng(path, error);
    if (!canOpen(path)) {
        if (error) *error = QCoreApplication::translate("Clip", "DarnToc opens Blackmagic RAW (.braw), ProRes (.mov) and CinemaDNG (.dng) clips.");
        return nullptr;
    }
    if (formatOf(path) == ClipFormat::ProRes)
        return ProResClip::openProRes(path, error);
    return BrawClip::openBraw(path, error);
}
