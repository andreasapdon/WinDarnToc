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
std::mutex gActivityLock;
QString gActivity;
constexpr qint64 kMaxBytes = 2'000'000;

void openFile()
{
    QDir().mkpath(Log::directory());
    gFile.setFileName(Log::filePath());
    gFile.open(QIODevice::Append | QIODevice::Text);
}

void write(const char *level, const QString &message)
{
    const QString line = QStringLiteral("%1 %2 %3\n")
                             .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs),
                                  QString::fromLatin1(level), message);
    qDebug().noquote() << line.trimmed();
    std::lock_guard<std::mutex> lock(gLock);
    if (!gFile.isOpen())
        return;
    gFile.write(line.toUtf8());
    gFile.flush();
    if (gFile.size() > kMaxBytes) {
        gFile.close();
        QFile::remove(Log::previousFilePath());
        QFile::rename(Log::filePath(), Log::previousFilePath());
        openFile();
    }
}
} // namespace

namespace Log {

QString directory()
{
    // %LOCALAPPDATA%\DarnToc\Logs
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("DarnToc/Logs"));
}

QString filePath() { return QDir(directory()).filePath(QStringLiteral("DarnToc.log")); }
QString previousFilePath() { return QDir(directory()).filePath(QStringLiteral("DarnToc.previous.log")); }

void init()
{
    std::lock_guard<std::mutex> lock(gLock);
    if (!gFile.isOpen())
        openFile();
}

void info(const QString &message)    { write("INFO ", message); }
void warning(const QString &message) { write("WARN ", message); }
void error(const QString &message)   { write("ERROR", message); }

void setActivity(const QString &activity)
{
    std::lock_guard<std::mutex> lock(gActivityLock);
    gActivity = activity;
}

QString currentActivity()
{
    std::lock_guard<std::mutex> lock(gActivityLock);
    return gActivity;
}

} // namespace Log
