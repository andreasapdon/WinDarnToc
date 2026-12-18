#pragma once

// Plain-text log at %LOCALAPPDATA%\DarnToc\DarnToc.log (rotated at 2 MB), also echoed to qDebug.
// Thread-safe. The future error-report feature sends this file.

#include <QString>

namespace Log {
void init();
void info(const QString &message);
void warning(const QString &message);
void error(const QString &message);
QString filePath();
}
