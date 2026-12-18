#include "Clip.h"

#include "braw/BrawClip.h"
#include "prores/ProResClip.h"

#include <QCoreApplication>
#include <QFileInfo>

ClipFormat Clip::formatOf(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("mov"), Qt::CaseInsensitive) == 0 ? ClipFormat::ProRes : ClipFormat::Braw;
}

bool Clip::canOpen(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("braw") || suffix == QLatin1String("mov");
}

QString Clip::openFilter()
{
    return QCoreApplication::translate("Clip", "Clips (*.braw *.mov);;Blackmagic RAW (*.braw);;ProRes (*.mov)");
}

std::shared_ptr<Clip> Clip::open(const QString &path, QString *error)
{
    if (!canOpen(path)) {
        if (error) *error = QCoreApplication::translate("Clip", "DarnToc opens Blackmagic RAW (.braw) and ProRes (.mov) clips.");
        return nullptr;
    }
    if (formatOf(path) == ClipFormat::ProRes)
        return ProResClip::openProRes(path, error);
    return BrawClip::openBraw(path, error);
}
