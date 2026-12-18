#pragma once

// Plain-text diagnostic log at %LOCALAPPDATA%\DarnToc\Logs\DarnToc.log, also echoed to qDebug.
// Thread-safe; every line is flushed. Rotates to DarnToc.previous.log at about 2 MB.

#include <QString>

namespace Log {
void init();
void info(const QString &message);
void warning(const QString &message);
void error(const QString &message);

QString directory();
QString filePath();
QString previousFilePath();

/// What the app is busy with, for hang reports (e.g. "Open clip A001.braw").
void setActivity(const QString &activity);
QString currentActivity();
}
