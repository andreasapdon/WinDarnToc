#include "Exporter.h"

#include "FileDates.h"
#include "Log.h"
#include "TrimHelper.h"
#include "Clip.h"
#include "cinemadng/DngSequence.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QStorageInfo>
#include <QThreadPool>

#include <windows.h>

namespace {
/// The SDK's trim-progress *value* isn't a usable 0…1 fraction, but its callbacks arrive at a steady
/// ~1.12 per frame (measured on macOS: 16166 for 14431 frames), so count them.
constexpr double kCallbacksPerFrame = 1.12;
}

Exporter::Exporter(QObject *parent) : QObject(parent)
{
    m_poll.setInterval(500);
    connect(&m_poll, &QTimer::timeout, this, &Exporter::pollProgress);
}

bool Exporter::canSkip() const
{
    return m_running && m_jobs.size() > 1 && !m_cancelling && !m_skipping && m_helper;
}

void Exporter::run(const QList<ExportJob> &jobs)
{
    if (m_running || jobs.isEmpty())
        return;
    m_jobs = jobs;
    m_running = true;
    m_cancelling = false;
    m_skipping = false;
    m_jobIndex = 0;
    m_completedBytes = 0;
    m_bytesWritten = 0;
    m_progress = 0;
    m_saved.clear();
    m_failures.clear();
    m_skipped = 0;
    m_bytesExpected = 0;
    for (const ExportJob &job : jobs)
        m_bytesExpected += expectedBytes(job);
    m_started.start();

    // Keep the PC awake (not the display) while exporting.
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    m_poll.start();
    emit runningChanged(true);
    startJob();
}

void Exporter::cancel()
{
    if (!m_running || m_cancelling)
        return;
    m_cancelling = true;
    Log::info(QStringLiteral("Export cancel requested"));
    if (m_helper)
        m_helper->stop();   // ends the helper; the partial file is then deleted
    emit progressChanged();
}

void Exporter::skipCurrent()
{
    if (!canSkip())
        return;
    m_skipping = true;
    Log::info(QStringLiteral("Export skip requested: %1").arg(m_currentName));
    m_helper->stop();
    emit progressChanged();
}

// ---- One job ---------------------------------------------------------------------------------

void Exporter::startJob()
{
    if (m_cancelling || m_jobIndex >= m_jobs.size()) {
        finishRun();
        return;
    }
    const ExportJob &job = m_jobs[m_jobIndex];
    m_jobIndex++;
    m_skipping = false;
    m_jobStarted.start();

    m_currentIsFolder = Clip::formatOf(job.sourcePath) == ClipFormat::CinemaDng;
    m_madeFolder = false;
    m_currentDestination = job.overwrite && !m_currentIsFolder ? job.destination : freePath(job.destination, m_currentIsFolder);
    m_currentName = QFileInfo(m_currentDestination).fileName();
    m_currentPartial = partialPath(m_currentDestination, m_currentIsFolder);
    m_currentJobBytes = expectedBytes(job);
    m_currentJobFrames = qMax<qint64>(job.frameCount, 1);
    Log::info(QStringLiteral("Export %1/%2: %3 frames %4+%5 → %6").arg(m_jobIndex).arg(m_jobs.size())
                  .arg(QFileInfo(job.sourcePath).fileName()).arg(job.startFrame).arg(job.frameCount)
                  .arg(QDir::toNativeSeparators(m_currentDestination)));
    emit progressChanged();

    if (QFileInfo(m_currentDestination).canonicalFilePath() == QFileInfo(job.sourcePath).canonicalFilePath()
        || QFileInfo(m_currentDestination).absoluteFilePath().compare(QFileInfo(job.sourcePath).absoluteFilePath(), Qt::CaseInsensitive) == 0) {
        m_failures << QStringLiteral("%1: %2").arg(m_currentName, tr("can't overwrite the source clip"));
        jobDone();
        return;
    }
    if (!m_currentIsFolder)
        QFile::remove(m_currentPartial);

    // The trim runs in a helper process so Cancel can stop it outright (the SDK ignores Abort).
    auto *helper = new TrimHelperProcess(this);
    m_helper = helper;
    connect(helper, &TrimHelperProcess::finished, this, &Exporter::onHelperFinished);
    helper->start(job.sourcePath, m_currentPartial, job.startFrame, job.frameCount);
}

void Exporter::onHelperFinished(bool success, const QString &error, bool stopped)
{
    TrimHelperProcess *helper = m_helper;
    const int callbacks = helper ? helper->callbacks() : 0;
    m_madeFolder = helper && helper->madeFolder();
    m_helper = nullptr;
    if (helper)
        helper->deleteLater();

    const ExportJob &job = m_jobs[m_jobIndex - 1];
    if (!success) {
        // The helper has exited, so nothing is writing the partial file any more.
        removePartial();
        if (m_cancelling || (stopped && !m_skipping)) {
            Log::info(QStringLiteral("Export cancelled"));
            m_cancelling = true;
            finishRun();
            return;
        }
        if (m_skipping) {
            // Not ticked off: the queue entry stays waiting for another run.
            m_skipped++;
            Log::info(QStringLiteral("Export skipped: %1").arg(m_currentName));
        } else {
            Log::error(QStringLiteral("Export failed: %1: %2").arg(m_currentName, error));
            m_failures << QStringLiteral("%1: %2").arg(m_currentName, error);
        }
        jobDone();
        return;
    }

    if (Clip::formatOf(job.sourcePath) == ClipFormat::Braw)
        Log::info(QStringLiteral("SDK trim progress: %1 callbacks for %2 frames").arg(callbacks).arg(job.frameCount));

    // Verify off the GUI thread: the new file must open and contain exactly the frames asked for.
    const QString partial = m_currentPartial;
    QPointer<Exporter> self(this);
    QThreadPool::globalInstance()->start([self, partial] {
        QString error;
        qint64 frames = -1;
        if (std::shared_ptr<Clip> clip = Clip::open(partial, &error))
            frames = qint64(clip->frameCount());
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, frames, error] {
            if (self)
                self->onVerified(frames, error);
        }, Qt::QueuedConnection);
    });
}

void Exporter::onVerified(qint64 frames, const QString &error)
{
    const ExportJob &job = m_jobs[m_jobIndex - 1];
    if (frames < 0) {
        removePartial();
        m_failures << QStringLiteral("%1: %2").arg(m_currentName, tr("the new file can't be opened (%1)").arg(error));
        jobDone();
        return;
    }
    if (frames != job.frameCount) {
        removePartial();
        m_failures << QStringLiteral("%1: %2").arg(m_currentName,
            tr("the new file has %1 frames, expected %2").arg(frames).arg(job.frameCount));
        jobDone();
        return;
    }

    if (job.overwrite && !m_currentIsFolder)
        QFile::remove(m_currentDestination);
    moveIntoPlace(0);
}

void Exporter::moveIntoPlace(int attempt)
{
    const ExportJob &job = m_jobs[m_jobIndex - 1];
    // Neither kind of rename replaces anything that has turned up under the name meanwhile.
    const bool renamed = m_currentIsFolder ? QDir().rename(m_currentPartial, m_currentDestination)
                                           : QFile::rename(m_currentPartial, m_currentDestination);
    // Windows won't rename a folder while a virus scanner or the search index has a file in it open.
    if (!renamed && m_currentIsFolder && attempt < 20 && !QFileInfo::exists(m_currentDestination)) {
        QTimer::singleShot(250, this, [this, attempt] { moveIntoPlace(attempt + 1); });
        return;
    }
    if (!renamed) {
        removePartial();
        m_failures << QStringLiteral("%1: %2").arg(m_currentName, tr("couldn't rename the finished file"));
        jobDone();
        return;
    }
    if (job.fileDate.isValid()) {
        QString dateError;
        if (FileDates::stamp(m_currentDestination, job.fileDate, &dateError))
            Log::info(QStringLiteral("Dated %1 %2 (corrected source date)").arg(m_currentName, job.fileDate.toString(Qt::ISODate)));
        else
            Log::warning(QStringLiteral("Couldn't set file date of %1: %2").arg(m_currentName, dateError));
    }
    Log::info(QStringLiteral("Export saved and verified: %1 (%2 s)").arg(m_currentName).arg(m_jobStarted.elapsed() / 1000));
    m_saved << m_currentDestination;
    emit jobSucceeded(job, m_currentDestination);
    jobDone();
}

void Exporter::removePartial()
{
    if (!m_currentIsFolder)
        QFile::remove(m_currentPartial);
    else if (m_madeFolder)
        QDir(m_currentPartial).removeRecursively();
    else   // stopped before it could say so: only an empty one can be ours
        QDir().rmdir(m_currentPartial);
}

void Exporter::jobDone()
{
    m_completedBytes += m_currentJobBytes;
    m_currentPartial.clear();
    if (m_cancelling)
        finishRun();
    else
        startJob();
}

void Exporter::finishRun()
{
    m_poll.stop();
    SetThreadExecutionState(ES_CONTINUOUS);
    const bool cancelled = m_cancelling;
    m_running = false;
    m_cancelling = false;
    m_skipping = false;
    m_currentPartial.clear();
    m_progress = 1;

    QStringList parts;
    if (!m_saved.isEmpty())
        parts << (m_saved.size() == 1 ? tr("Saved and verified %1").arg(QFileInfo(m_saved[0]).fileName())
                                      : tr("Saved and verified %1 clips").arg(m_saved.size()));
    if (m_skipped > 0)
        parts << tr("%1 skipped").arg(m_skipped);
    if (cancelled)
        parts << tr("export cancelled");
    if (!m_failures.isEmpty())
        parts << tr("%1 failed").arg(m_failures.size());
    Log::info(QStringLiteral("Export run finished: %1 saved, %2 skipped, %3 failed%4").arg(m_saved.size())
                  .arg(m_skipped).arg(m_failures.size()).arg(cancelled ? QStringLiteral(", cancelled") : QString()));

    emit runningChanged(false);
    emit runFinished(parts.join(QStringLiteral(" · ")), m_failures, m_saved);
}

// ---- Progress --------------------------------------------------------------------------------

void Exporter::pollProgress()
{
    if (!m_running)
        return;
    // Progress comes from the SDK's callbacks relayed by the helper: never stat the file being
    // written (on macOS/exFAT that could deadlock against the SDK's writes).
    qint64 current = 0;
    if (!m_currentPartial.isEmpty() && m_helper) {
        double fraction = m_helper->fraction();
        if (fraction < 0)
            fraction = qMin(double(m_helper->callbacks()) / (double(m_currentJobFrames) * kCallbacksPerFrame), 1.0);
        current = qint64(double(m_currentJobBytes) * fraction);
    }
    m_bytesWritten = m_completedBytes + current;
    if (m_bytesExpected > 0)
        m_progress = qMin(double(m_bytesWritten) / double(m_bytesExpected), 0.999);
    emit progressChanged();
}

QString Exporter::statusLine() const
{
    const auto gb = [](qint64 b) { return QString::number(double(b) / 1e9, 'f', 1); };
    const double elapsed = m_started.isValid() ? m_started.elapsed() / 1000.0 : 0;
    QStringList parts{QStringLiteral("%1%").arg(int(m_progress * 100))};
    if (m_bytesExpected > 0)
        parts << tr("%1 of %2 GB").arg(gb(m_bytesWritten), gb(m_bytesExpected));
    parts << tr("%1 elapsed").arg(clock(elapsed));
    if (m_progress > 0.02)
        parts << tr("about %1 left").arg(clock(elapsed / m_progress - elapsed));
    return parts.join(QStringLiteral(" · "));
}

// ---- Helpers ---------------------------------------------------------------------------------

qint64 Exporter::expectedBytes(const QString &source, qint64 frames, qint64 sourceFrames)
{
    const QFileInfo file(source);
    const qint64 size = file.isDir() ? DngSequence::size(source) : file.size();
    return qint64(double(size) * double(frames) / double(qMax<qint64>(sourceFrames, 1)));
}

qint64 Exporter::expectedBytes(const ExportJob &job)
{
    return expectedBytes(job.sourcePath, job.frameCount, job.sourceFrameCount);
}

qint64 Exporter::spaceNeeded(qint64 bytes)
{
    return bytes + bytes / 20 + 256'000'000;
}

qint64 Exporter::freeBytes(const QString &folder)
{
    QStorageInfo info(folder);
    if (!info.isValid() || !info.isReady())
        return -1;
    return info.bytesAvailable();
}

QString Exporter::gigabytes(qint64 bytes)
{
    return tr("%1 GB").arg(QString::number(double(bytes) / 1e9, 'f', 1));
}

QString Exporter::clock(double seconds)
{
    const int s = int(qMax(seconds, 0.0));
    return s >= 3600 ? QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'))
                     : QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

/// "name.braw" → "name 2.braw", "name 3.braw"… if taken. A folder's name has no extension, only perhaps dots.
QString Exporter::freePath(const QString &path, bool isFolder)
{
    if (!QFileInfo::exists(path))
        return path;
    const QFileInfo info(path);
    for (int n = 2;; n++) {
        const QString candidate = isFolder ? QStringLiteral("%1 %2").arg(path).arg(n)
            : info.dir().filePath(QStringLiteral("%1 %2.%3").arg(info.completeBaseName()).arg(n).arg(info.suffix()));
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
}

QString Exporter::partialPath(const QString &destination, bool isFolder)
{
    if (isFolder) {
        // One left by a crash isn't deleted: this export uses another name.
        QString partial = destination + QStringLiteral(".partial");
        for (int n = 2; QFileInfo::exists(partial); n++)
            partial = QStringLiteral("%1 %2.partial").arg(destination).arg(n);
        return partial;
    }
    const QFileInfo info(destination);
    return info.dir().filePath(QStringLiteral("%1.partial.%2").arg(info.completeBaseName(), info.suffix()));
}
