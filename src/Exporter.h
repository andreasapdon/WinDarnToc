#pragma once

// Runs export jobs one after another. Every job writes to "<name>.partial.braw", is reopened and
// frame-counted, and only then renamed, so an interrupted or bad export never looks like a clip.
// A CinemaDNG trim is a folder, "<name>.partial" until it's finished. An existing folder is never replaced.
// Port of the Mac Exporter.swift.

#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QUuid>

class TrimHelperProcess;

struct ExportJob
{
    QString sourcePath;
    qint64 startFrame = 0;
    qint64 frameCount = 0;
    qint64 sourceFrameCount = 0;
    QString destination;
    /// Overwrite an existing file at `destination` (the save dialog already asked). Otherwise, and always for
    /// a CinemaDNG folder, pick a free name.
    bool overwrite = false;
    /// Queue item this job came from, if any.
    QUuid queueItemId;
    /// Corrected date for the new file (source clip had a future file date), or invalid to leave it.
    QDateTime fileDate;
};

class Exporter : public QObject
{
    Q_OBJECT
public:
    explicit Exporter(QObject *parent = nullptr);

    bool isRunning() const { return m_running; }
    bool isCancelling() const { return m_cancelling; }
    bool canSkip() const;
    int jobIndex() const { return m_jobIndex; }
    int jobTotal() const { return m_jobs.size(); }
    QString currentName() const { return m_currentName; }
    double progress() const { return m_progress; }
    /// e.g. "42% · 12.3 of 29.1 GB · 1:23 elapsed · about 2:10 left"
    QString statusLine() const;

    void run(const QList<ExportJob> &jobs);
    void cancel();
    /// Stop the clip being trimmed and go on to the next. Its partial file is deleted, as with Cancel.
    void skipCurrent();

    /// Lossless copy, so output ≈ source size × share of frames kept.
    static qint64 expectedBytes(const QString &source, qint64 frames, qint64 sourceFrames);
    static qint64 expectedBytes(const ExportJob &job);
    /// The estimate plus 5% and 256 MB, because frame sizes vary within a clip.
    static qint64 spaceNeeded(qint64 bytes);
    /// Free space on the drive holding `folder`, or -1 if Windows won't say.
    static qint64 freeBytes(const QString &folder);
    static QString gigabytes(qint64 bytes);
    /// `path`, or if that's taken the same name with a number.
    static QString freePath(const QString &path, bool isFolder);
    static QString clock(double seconds);

signals:
    void progressChanged();
    void runningChanged(bool running);
    void jobSucceeded(const ExportJob &job, const QString &savedPath);
    /// `summary` for the status bar; `failures` non-empty if any job failed.
    void runFinished(const QString &summary, const QStringList &failures, const QStringList &savedPaths);

private:
    void startJob();
    void onHelperFinished(bool success, const QString &error, bool stopped);
    void onVerified(qint64 frames, const QString &error);
    void moveIntoPlace(int attempt);
    /// Deletes what this export has written so far, and nothing else.
    void removePartial();
    void jobDone();
    void finishRun();
    void pollProgress();
    static QString partialPath(const QString &destination, bool isFolder);

    QList<ExportJob> m_jobs;
    int m_jobIndex = 0;   // 1-based while running
    bool m_running = false;
    bool m_cancelling = false;
    bool m_skipping = false;
    QString m_currentName;
    QString m_currentDestination;
    QString m_currentPartial;
    bool m_currentIsFolder = false;
    bool m_madeFolder = false;   // the helper made m_currentPartial, so it's ours to delete
    QPointer<TrimHelperProcess> m_helper;
    QElapsedTimer m_started;
    QElapsedTimer m_jobStarted;
    QTimer m_poll;

    qint64 m_bytesExpected = 0;
    qint64 m_completedBytes = 0;
    qint64 m_bytesWritten = 0;
    qint64 m_currentJobBytes = 0;
    qint64 m_currentJobFrames = 1;
    double m_progress = 0;

    QStringList m_saved;
    QStringList m_failures;
    int m_skipped = 0;
};
