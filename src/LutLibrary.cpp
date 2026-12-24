#include "LutLibrary.h"

#include "Log.h"

#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QVariantMap>

#include <algorithm>

namespace {
QString slotKey(LutLibrary::Slot slot)
{
    return slot == LutLibrary::Slot::Current ? QStringLiteral("looks/current") : QStringLiteral("looks/previous");
}

QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
}

QString LookChoice::stored() const
{
    switch (kind) {
    case Kind::ClipLut: return QStringLiteral("clip");
    case Kind::Rec709:  return QStringLiteral("rec709");
    case Kind::User:    break;
    }
    return QStringLiteral("user:") + name;
}

std::optional<LookChoice> LookChoice::fromStored(const QString &text)
{
    if (text == QLatin1String("clip"))
        return LookChoice{Kind::ClipLut, {}};
    if (text == QLatin1String("rec709"))
        return LookChoice{Kind::Rec709, {}};
    if (text.startsWith(QLatin1String("user:")))
        return user(text.mid(5));
    return std::nullopt;
}

LutLibrary::LutLibrary()
    : m_folder(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("LUTs")))
{
    refresh();
}

void LutLibrary::refresh()
{
    m_names.clear();
    for (const QFileInfo &info : QDir(m_folder).entryInfoList({QStringLiteral("*.cube")}, QDir::Files))
        m_names << info.completeBaseName();
    QCollator order;
    order.setNumericMode(true);
    order.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(m_names.begin(), m_names.end(), order);
}

QString LutLibrary::file(const QString &name) const { return QDir(m_folder).filePath(name + QStringLiteral(".cube")); }

std::shared_ptr<const LutCube> LutLibrary::cube(const QString &name, QString *error)
{
    for (const auto &[known, cube] : m_loaded)
        if (known == name)
            return cube;
    QElapsedTimer timer;
    timer.start();
    const std::shared_ptr<const LutCube> cube = LutCube::load(file(name), error);
    if (!cube)
        return nullptr;
    Log::info(QStringLiteral("Read LUT %1 in %2 ms").arg(name).arg(timer.elapsed()));
    m_loaded.append({name, cube});
    if (m_loaded.size() > 2)
        m_loaded.removeFirst();
    return cube;
}

QString LutLibrary::add(const QString &path, QString *error)
{
    if (!LutCube::load(path, error))
        return {};
    const QByteArray data = contents(path);
    QDir().mkpath(m_folder);
    const QString base = QFileInfo(path).completeBaseName();
    QString name = base;
    for (int number = 2; QFileInfo::exists(file(name)); number++) {
        if (contents(file(name)) == data)
            return QFileInfo(QFileInfo(file(name)).canonicalFilePath()).completeBaseName();   // with the case it has on disk
        name = QStringLiteral("%1 %2").arg(base).arg(number);
    }
    QSaveFile out(file(name));
    if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.commit()) {
        if (error)
            *error = out.errorString();
        return {};
    }
    Log::info(QStringLiteral("LUT added: %1").arg(name));
    refresh();
    return name;
}

bool LutLibrary::remove(const QString &name, QString *error)
{
    QFile lut(file(name));
    if (!lut.moveToTrash()) {
        if (error)
            *error = lut.errorString();
        return false;
    }
    Log::info(QStringLiteral("LUT removed: %1").arg(name));
    m_loaded.removeIf([&](const auto &entry) { return entry.first == name; });
    refresh();
    return true;
}

std::optional<LookChoice> LutLibrary::choice(Slot slot, const QString &footage)
{
    return LookChoice::fromStored(QSettings().value(slotKey(slot)).toMap().value(footage).toString());
}

void LutLibrary::remember(const LookChoice &choice, Slot slot, const QString &footage)
{
    QSettings settings;
    QVariantMap all = settings.value(slotKey(slot)).toMap();
    all.insert(footage, choice.stored());
    settings.setValue(slotKey(slot), all);
}
