#include "Log.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#include <mutex>

namespace {
std::mutex gLock;
QFile gFile;

void write(const char *level, const QString &message)
{
    const QString line = QStringLiteral("%1 %2 %3\n")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                                  QString::fromLatin1(level), message);
    qDebug().noquote() << line.trimmed();
    std::lock_guard<std::mutex> lock(gLock);
    if (gFile.isOpen()) {
        gFile.write(line.toUtf8());
        gFile.flush();
    }
}
} // namespace

namespace Log {

QString filePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir(dir).filePath(QStringLiteral("DarnToc.log"));
}

void init()
{
    std::lock_guard<std::mutex> lock(gLock);
    if (gFile.isOpen())
        return;
    const QString path = filePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (QFileInfo(path).size() > 2 * 1024 * 1024) {
        QFile::remove(path + QStringLiteral(".1"));
        QFile::rename(path, path + QStringLiteral(".1"));
    }
    gFile.setFileName(path);
    gFile.open(QIODevice::Append | QIODevice::Text);
}

void info(const QString &message)    { write("INFO ", message); }
void warning(const QString &message) { write("WARN ", message); }
void error(const QString &message)   { write("ERROR", message); }

} // namespace Log
