#pragma once

// Trims run in a child copy of DarnToc ("DarnToc.exe --trim-helper …"). The Blackmagic RAW SDK ignores
// Abort on trim jobs and keeps writing until the whole range is copied, so the only way to make Cancel
// actually stop is to end the process doing the writing. Same protocol as the Mac version:
//   p <n>        SDK progress callbacks so far (about 1.12 per frame)
//   f <x>        progress fraction 0…1 (formats whose trimmer reports one)
//   made         the destination folder is there, and it's the helper that made it (CinemaDNG)
//   log <text>   a line for DarnToc's log
//   done         the trim finished
//   err <text>   the trim failed
// The child quits on its own if its stdin closes, so it never outlives DarnToc.

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

namespace TrimHelperChild {
constexpr const char *flag = "--trim-helper";
/// Child side. `args`: source path, destination path, start frame, frame count. Never returns.
[[noreturn]] void run(const QStringList &args);
}

/// Parent side: one trim in a child process.
class TrimHelperProcess : public QObject
{
    Q_OBJECT
public:
    explicit TrimHelperProcess(QObject *parent = nullptr);
    ~TrimHelperProcess() override;

    void start(const QString &source, const QString &destination, qint64 startFrame, qint64 frameCount);
    /// Ends the child now. Safe to call any number of times.
    void stop();

    int callbacks() const { return m_callbacks; }
    /// Progress as 0…1 for formats that report one, otherwise -1.
    double fraction() const { return m_fraction; }
    /// True once the child has made the destination folder itself, so that deleting it is safe.
    bool madeFolder() const { return m_madeFolder; }

signals:
    /// Exactly once. `stopped`: stop() ended it.
    void finished(bool success, const QString &error, bool stopped);

private:
    void readOutput();
    void handleLine(const QString &line);
    void onProcessFinished();

    QProcess m_process;
    QByteArray m_pending;
    int m_callbacks = 0;
    double m_fraction = -1;
    bool m_madeFolder = false;
    bool m_done = false;
    bool m_stopped = false;
    bool m_reported = false;
    QString m_errorText;
};
