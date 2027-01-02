#include "TrimHelper.h"

#include "Log.h"
#include "braw/BrawClip.h"
#include "cinemadng/DngClip.h"
#include "prores/ProResClip.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

// ---------------------------------------------------------------------------------------------
// Child side
// ---------------------------------------------------------------------------------------------

namespace {

std::mutex gOutLock;

void send(const QString &line)
{
    QString clean = line;
    clean.replace(QLatin1Char('\n'), QLatin1Char(' ')).replace(QLatin1Char('\r'), QLatin1Char(' '));
    const QByteArray bytes = (clean + QLatin1Char('\n')).toUtf8();
    std::lock_guard<std::mutex> lock(gOutLock);
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.constData(), DWORD(bytes.size()), &written, nullptr);
}

/// Ends the helper with no teardown: the SDK's static destructors can race the clip's background
/// teardown and crash the helper after a successful trim (seen on macOS).
[[noreturn]] void quitNow(int status)
{
    TerminateProcess(GetCurrentProcess(), UINT(status));
    for (;;) {}
}

} // namespace

void TrimHelperChild::run(const QStringList &args)
{
    bool startOk = false, countOk = false;
    const quint64 start = args.size() == 4 ? args[2].toULongLong(&startOk) : 0;
    const quint64 count = args.size() == 4 ? args[3].toULongLong(&countOk) : 0;
    if (!startOk || !countOk) {
        send(QStringLiteral("err bad helper arguments"));
        quitNow(2);
    }

    // Quit if DarnToc goes away (its end of our stdin closes).
    std::thread([] {
        char buffer[256];
        DWORD read = 0;
        while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, sizeof buffer, &read, nullptr) && read > 0) {}
        quitNow(3);
    }).detach();

    const QString source = args[0];
    const QString destination = args[1];
    if (const ClipFormat format = Clip::formatOf(source); format != ClipFormat::Braw) {
        int last = -1;
        QString error, note;
        QElapsedTimer timer;
        timer.start();
        const auto progress = [&last](double fraction) {
            const int step = int(fraction * 1000);
            if (step != last) {
                last = step;
                send(QStringLiteral("f %1").arg(fraction, 0, 'f', 4));
            }
        };
        const bool isDng = format == ClipFormat::CinemaDng;
        const bool ok = isDng ? DngClip::trim(source, destination, start, count, [] { send(QStringLiteral("made")); }, progress,
                                              [](const QString &m) { send(QStringLiteral("log ") + m); }, &error)
                              : ProResClip::trim(source, destination, start, count, progress, &error, &note);
        if (!note.isEmpty())
            send(QStringLiteral("log ") + note);
        if (ok) {
            const double seconds = std::max(0.001, timer.elapsed() / 1000.0);
            const double mb = (isDng ? DngSequence::size(destination) : QFileInfo(destination).size()) / 1048576.0;
            send(QStringLiteral("log %1 copy: %2 MB in %3 s (%4 MB/s)")
                     .arg(isDng ? QStringLiteral("CinemaDNG") : QStringLiteral("ProRes")).arg(mb, 0, 'f', 0).arg(seconds, 0, 'f', 1).arg(mb / seconds, 0, 'f', 0));
        }
        send(ok ? QStringLiteral("done") : QStringLiteral("err ") + error);
        quitNow(ok ? 0 : 1);
    }

    BrawClip::setLogHandler([](const QString &m) { send(QStringLiteral("log ") + m); });

    QString error;
    std::shared_ptr<BrawClip> clip = BrawClip::openBraw(source, &error);
    if (!clip) {
        send(QStringLiteral("err ") + error);
        quitNow(1);
    }

    std::mutex lock;
    std::condition_variable cv;
    bool finished = false;
    QString failure;
    std::atomic<int> callbacks{0};

    const bool started = clip->trim(destination, start, count,
        [&](float) {
            const int n = ++callbacks;
            if (n % 25 == 0)
                send(QStringLiteral("p %1").arg(n));
        },
        [&](QString err) {
            std::lock_guard<std::mutex> g(lock);
            failure = err;
            finished = true;
            cv.notify_all();
        },
        &error);
    if (!started) {
        send(QStringLiteral("err ") + error);
        quitNow(1);
    }

    {
        std::unique_lock<std::mutex> g(lock);
        cv.wait(g, [&] { return finished; });
    }
    send(QStringLiteral("p %1").arg(callbacks.load()));
    if (!failure.isEmpty()) {
        send(QStringLiteral("err ") + failure);
        quitNow(1);
    }
    send(QStringLiteral("done"));
    quitNow(0);   // the clip is never released: no teardown to race
}

// ---------------------------------------------------------------------------------------------
// Parent side
// ---------------------------------------------------------------------------------------------

TrimHelperProcess::TrimHelperProcess(QObject *parent) : QObject(parent)
{
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    m_process.setStandardErrorFile(QProcess::nullDevice());
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &TrimHelperProcess::readOutput);
    connect(&m_process, &QProcess::finished, this, &TrimHelperProcess::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart && !m_reported) {
            m_reported = true;
            Log::error(QStringLiteral("Export helper failed to start: %1").arg(m_process.errorString()));
            emit finished(false, tr("can't start the export helper"), m_stopped);
        }
    });
}

TrimHelperProcess::~TrimHelperProcess()
{
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

void TrimHelperProcess::start(const QString &source, const QString &destination, qint64 startFrame, qint64 frameCount)
{
    // stdin stays open on our side; the child quits when it closes (DarnToc exits or crashes).
    m_process.start(QCoreApplication::applicationFilePath(),
                    {QString::fromLatin1(TrimHelperChild::flag), source, destination,
                     QString::number(startFrame), QString::number(frameCount)});
    if (m_process.waitForStarted(5000))
        Log::info(QStringLiteral("Export helper started (pid %1)").arg(m_process.processId()));
    if (m_stopped)
        m_process.kill();   // Cancel came in while starting
}

void TrimHelperProcess::stop()
{
    if (m_stopped)
        return;
    m_stopped = true;
    if (m_process.state() != QProcess::NotRunning)
        m_process.kill();
}

void TrimHelperProcess::readOutput()
{
    m_pending += m_process.readAllStandardOutput();
    int newline;
    while ((newline = m_pending.indexOf('\n')) >= 0) {
        const QString line = QString::fromUtf8(m_pending.left(newline)).trimmed();
        m_pending.remove(0, newline + 1);
        handleLine(line);
    }
}

void TrimHelperProcess::handleLine(const QString &line)
{
    if (line.startsWith(QLatin1String("p "))) {
        m_callbacks = line.mid(2).toInt();
    } else if (line.startsWith(QLatin1String("f "))) {
        m_fraction = qBound(0.0, line.mid(2).toDouble(), 1.0);
    } else if (line == QLatin1String("made")) {
        m_madeFolder = true;
    } else if (line.startsWith(QLatin1String("log "))) {
        Log::info(QStringLiteral("Helper: ") + line.mid(4));
    } else if (line == QLatin1String("done")) {
        m_done = true;
    } else if (line.startsWith(QLatin1String("err "))) {
        m_errorText = line.mid(4);
    }
}

void TrimHelperProcess::onProcessFinished()
{
    readOutput();
    if (m_reported)
        return;
    m_reported = true;
    const int status = m_process.exitCode();
    if (m_stopped) {
        Log::info(QStringLiteral("Export helper stopped"));
        emit finished(false, QString(), true);
    } else if (m_done) {
        // The trim reported success; the caller still verifies the new file.
        if (status != 0)
            Log::warning(QStringLiteral("Export helper finished the trim, then exited with status %1").arg(status));
        emit finished(true, QString(), false);
    } else {
        Log::error(QStringLiteral("Export helper exited with status %1%2").arg(status)
                       .arg(m_errorText.isEmpty() ? QString() : QStringLiteral(": ") + m_errorText));
        emit finished(false, m_errorText.isEmpty() ? tr("the export helper stopped unexpectedly") : m_errorText, false);
    }
}
