#include "ClipInfo.h"

#include <QCoreApplication>
#include <QStringList>

#include <cmath>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("ClipInfo", text); }

struct Item { const char *key; const char *label; };

// In the order shown. The labels are the Mac version's.
const Item kClip[] = {
    {"camera_type", QT_TRANSLATE_NOOP("ClipInfo", "Camera")}, {"codec", QT_TRANSLATE_NOOP("ClipInfo", "Codec")},
    {"resolution", QT_TRANSLATE_NOOP("ClipInfo", "Resolution")}, {"frame_rate", QT_TRANSLATE_NOOP("ClipInfo", "Frame rate")},
    {"start_timecode", QT_TRANSLATE_NOOP("ClipInfo", "Start timecode")}, {"lens_type", QT_TRANSLATE_NOOP("ClipInfo", "Lens")},
    {"firmware_version", QT_TRANSLATE_NOOP("ClipInfo", "Firmware")}, {"date_recorded", QT_TRANSLATE_NOOP("ClipInfo", "Recorded")},
    {"clip_number", QT_TRANSLATE_NOOP("ClipInfo", "Clip")}, {"reel_name", QT_TRANSLATE_NOOP("ClipInfo", "Reel")},
    {"missing_frames", nullptr}, {"scene", nullptr}, {"take", nullptr}, {"good_take", nullptr}, {"camera_number", nullptr}, {"location", nullptr},
    {"braw_compression_ratio", QT_TRANSLATE_NOOP("ClipInfo", "Compression")}, {"shutter_type", nullptr},
    {"viewing_gamma", QT_TRANSLATE_NOOP("ClipInfo", "Gamma")}, {"viewing_gamut", QT_TRANSLATE_NOOP("ClipInfo", "Gamut")},
    {"post_3dlut_embedded_title", QT_TRANSLATE_NOOP("ClipInfo", "Embedded LUT")},
    {"colour_primaries", QT_TRANSLATE_NOOP("ClipInfo", "Colour primaries")},
    {"transfer_function", QT_TRANSLATE_NOOP("ClipInfo", "Transfer function")}, {"ycbcr_matrix", QT_TRANSLATE_NOOP("ClipInfo", "YCbCr matrix")},
};
const Item kFrame[] = {
    {"iso", QT_TRANSLATE_NOOP("ClipInfo", "ISO")}, {"processing_iso", QT_TRANSLATE_NOOP("ClipInfo", "ISO (processing)")},
    {"white_balance_kelvin", QT_TRANSLATE_NOOP("ClipInfo", "White balance")},
    {"processing_white_balance_kelvin", QT_TRANSLATE_NOOP("ClipInfo", "White balance (processing)")},
    {"white_balance_tint", QT_TRANSLATE_NOOP("ClipInfo", "Tint")},
    {"processing_white_balance_tint", QT_TRANSLATE_NOOP("ClipInfo", "Tint (processing)")},
    {"exposure", nullptr}, {"processing_exposure", QT_TRANSLATE_NOOP("ClipInfo", "Exposure (processing)")},
    {"shutter_value", nullptr}, {"aperture", nullptr}, {"focal_length", nullptr}, {"distance", nullptr}, {"timecode", nullptr},
};

QString format(const QVariant &value)
{
    if (value.typeId() == QMetaType::Double) {
        const double d = value.toDouble();
        return d == std::round(d) ? QString::number(qint64(d)) : QString::number(d, 'f', 2);
    }
    if (value.typeId() == QMetaType::QVariantList) {
        QStringList parts;
        for (const QVariant &v : value.toList())
            parts << format(v);
        return parts.join(QStringLiteral(", "));
    }
    return value.toString();
}

QString labelFor(const Item &item)
{
    if (item.label != nullptr)
        return tr(item.label);
    QString words = QString::fromLatin1(item.key).replace(QLatin1Char('_'), QLatin1Char(' '));
    words[0] = words[0].toUpper();
    return words;
}

template <size_t N>
QString section(const QString &title, const QVariantMap &map, const Item (&items)[N])
{
    QString html = QStringLiteral("<td style='padding-right:32px;' valign='top'><p><b>%1</b></p><table cellspacing='2'>").arg(title.toHtmlEscaped());
    bool any = false;
    for (const Item &item : items) {
        const QString key = QString::fromLatin1(item.key);
        QString value = format(map.value(key));
        if (value.isEmpty())
            continue;
        any = true;
        if (key.endsWith(QLatin1String("white_balance_kelvin")))
            value += QStringLiteral(" K");
        else if (key == QLatin1String("focal_length") && !value.endsWith(QLatin1String("mm")))
            value += QStringLiteral(" mm");
        html += QStringLiteral("<tr><td align='right' style='color:#b0b0b0; padding-right:12px;'>%1</td><td>%2</td></tr>")
                    .arg(labelFor(item).toHtmlEscaped(), value.toHtmlEscaped());
    }
    if (!any)
        html += QStringLiteral("<tr><td style='color:#b0b0b0;'>%1</td></tr>").arg(tr("Reading…").toHtmlEscaped());
    return html + QStringLiteral("</table></td>");
}

} // namespace

QString ClipInfo::overlayHtml(const QString &fileName, const QVariantMap &clip, const QString &frameTitle, const QVariantMap &frame)
{
    return QStringLiteral("<p style='font-size:12pt;'><b>%1</b></p><table><tr>%2%3</tr></table>")
        .arg(fileName.toHtmlEscaped(), section(tr("Clip"), clip, kClip), section(frameTitle, frame, kFrame));
}
