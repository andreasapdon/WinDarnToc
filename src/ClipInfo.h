#pragma once

#include <QString>
#include <QVariantMap>

/// The main Clip Info values, as HTML, for showing over the picture in the picture-only view.
namespace ClipInfo {
QString overlayHtml(const QString &fileName, const QVariantMap &clip, const QString &frameTitle, const QVariantMap &frame);
}
