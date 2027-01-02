#include "Diagnostics.h"

#include "Log.h"
#include "cinemadng/DngSequence.h"
#include "braw/BrawClip.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QSysInfo>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <windows.h>
#include <dbghelp.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Diagnostics", text); }

bool gPreviousAbnormal = false;
const char *kSessionKey = "diagnostics/sessionOpen";

// ---- Hang watchdog ---------------------------------------------------------------------------
// The GUI thread stamps a heartbeat 4× a second. A watchdog thread logs when it stops (the app
// "not responding"), with what it was busy with, even if the user then ends it in Task Manager.
// Modal dialogs run their own event loop, so they don't count as hangs.

std::atomic<qint64> gLastBeatMs{0};

qint64 nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void startWatchdog()
{
    gLastBeatMs = nowMs();
    auto *heartbeat = new QTimer(qApp);
    QObject::connect(heartbeat, &QTimer::timeout, [] { gLastBeatMs = nowMs(); });
    heartbeat->start(250);

    std::thread([] {
        bool stalled = false;
        qint64 nextReminder = 30;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const qint64 gap = (nowMs() - gLastBeatMs.load()) / 1000;
            if (gap >= 3) {
                const QString busy = Log::currentActivity().isEmpty() ? QStringLiteral("unknown (no step in progress)")
                                                                      : Log::currentActivity();
                if (!stalled) {
                    stalled = true;
                    nextReminder = 30;
                    Log::warning(QStringLiteral("App not responding (GUI thread blocked for %1 s). Busy with: %2").arg(gap).arg(busy));
                } else if (gap >= nextReminder) {
                    Log::warning(QStringLiteral("Still not responding after %1 s. Busy with: %2").arg(gap).arg(busy));
                    nextReminder *= 2;
                }
            } else if (stalled) {
                stalled = false;
                Log::info(QStringLiteral("App responding again"));
            }
        }
    }).detach();
}

// ---- Crash dumps -----------------------------------------------------------------------------

LONG WINAPI crashHandler(EXCEPTION_POINTERS *info)
{
    const DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
    const void *address = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr;
    Log::error(QStringLiteral("Crash: exception 0x%1 at %2. Busy with: %3")
                   .arg(quint32(code), 8, 16, QLatin1Char('0'))
                   .arg(quintptr(address), 0, 16)
                   .arg(Log::currentActivity()));

    const QString path = QDir(Log::directory()).filePath(
        QStringLiteral("DarnToc-crash-%1.dmp").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))));
    HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exception{GetCurrentThreadId(), info, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
                          info ? &exception : nullptr, nullptr, nullptr);
        CloseHandle(file);
        Log::error(QStringLiteral("Crash dump written: %1").arg(QFileInfo(path).fileName()));
    }
    return EXCEPTION_CONTINUE_SEARCH;   // let Windows report it as usual
}

// ---- Minimal .zip writer (stored, no compression) --------------------------------------------

quint32 crc32(const QByteArray &data)
{
    static quint32 table[256];
    static bool ready = false;
    if (!ready) {
        for (quint32 i = 0; i < 256; i++) {
            quint32 c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    quint32 crc = 0xFFFFFFFFu;
    for (const char ch : data)
        crc = table[(crc ^ quint8(ch)) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

void put16(QByteArray &b, quint16 v) { b.append(char(v & 0xFF)); b.append(char(v >> 8)); }
void put32(QByteArray &b, quint32 v) { put16(b, quint16(v & 0xFFFF)); put16(b, quint16(v >> 16)); }

bool writeZip(const QString &zipPath, const QList<std::pair<QString, QString>> &entries)   // (name in zip, file on disk)
{
    QFile out(zipPath);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    const QDateTime now = QDateTime::currentDateTime();
    const quint16 dosTime = quint16((now.time().hour() << 11) | (now.time().minute() << 5) | (now.time().second() / 2));
    const quint16 dosDate = quint16(((now.date().year() - 1980) << 9) | (now.date().month() << 5) | now.date().day());
    QByteArray central;
    quint16 count = 0;
    for (const auto &[name, path] : entries) {
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly))
            continue;
        const QByteArray data = in.readAll();
        const QByteArray utf8Name = name.toUtf8();
        const quint32 crc = crc32(data);
        const quint32 offset = quint32(out.pos());

        QByteArray local;
        put32(local, 0x04034b50); put16(local, 20); put16(local, 0x0800); put16(local, 0);
        put16(local, dosTime); put16(local, dosDate); put32(local, crc);
        put32(local, quint32(data.size())); put32(local, quint32(data.size()));
        put16(local, quint16(utf8Name.size())); put16(local, 0);
        out.write(local);
        out.write(utf8Name);
        out.write(data);

        put32(central, 0x02014b50); put16(central, 20); put16(central, 20); put16(central, 0x0800); put16(central, 0);
        put16(central, dosTime); put16(central, dosDate); put32(central, crc);
        put32(central, quint32(data.size())); put32(central, quint32(data.size()));
        put16(central, quint16(utf8Name.size())); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0); put32(central, 0); put32(central, offset);
        central.append(utf8Name);
        count++;
    }
    const quint32 centralOffset = quint32(out.pos());
    out.write(central);
    QByteArray end;
    put32(end, 0x06054b50); put16(end, 0); put16(end, 0); put16(end, count); put16(end, count);
    put32(end, quint32(central.size())); put32(end, centralOffset); put16(end, 0);
    out.write(end);
    return out.error() == QFileDevice::NoError;
}

// ---- Report ----------------------------------------------------------------------------------

QString appVersion() { return QCoreApplication::applicationVersion(); }
QString reportSubject() { return QStringLiteral("DarnToc %1 (Windows) error report").arg(appVersion()); }

/// "DarnToc Report 2026-12-18-1512.zip" in the temp folder: one text file with both logs,
/// plus the newest crash dumps from the last 14 days.
QString makeReportZip()
{
    const QString name = QStringLiteral("DarnToc Report %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd-HHmm")));
    const QString work = QDir(QDir::tempPath()).filePath(QStringLiteral("DarnToc Report"));
    QDir(work).removeRecursively();
    QDir().mkpath(work);

    QString text = QStringLiteral("DarnToc diagnostic report\n\n") + Diagnostics::systemSummary() + QLatin1Char('\n');
    for (const auto &[title, path] : {std::pair{QStringLiteral("Previous log"), Log::previousFilePath()},
                                      std::pair{QStringLiteral("Current log"), Log::filePath()}}) {
        QFile log(path);
        if (log.open(QIODevice::ReadOnly)) {
            const QString contents = QString::fromUtf8(log.readAll());
            if (!contents.isEmpty())
                text += QStringLiteral("\n\n===== %1 =====\n\n").arg(title) + contents;
        }
    }
    const QString textPath = QDir(work).filePath(name + QStringLiteral(".txt"));
    QFile textFile(textPath);
    if (!textFile.open(QIODevice::WriteOnly))
        return {};
    textFile.write(text.toUtf8());
    textFile.close();

    QList<std::pair<QString, QString>> entries{{name + QLatin1Char('/') + name + QStringLiteral(".txt"), textPath}};
    QFileInfoList dumps = QDir(Log::directory()).entryInfoList({QStringLiteral("DarnToc-crash-*.dmp")}, QDir::Files, QDir::Time);
    const QDateTime cutoff = QDateTime::currentDateTime().addDays(-14);
    int added = 0;
    for (const QFileInfo &dump : dumps) {
        if (dump.lastModified() < cutoff || added >= 3)
            break;
        entries.append({name + QLatin1Char('/') + dump.fileName(), dump.absoluteFilePath()});
        added++;
    }

    const QString zip = QDir(work).filePath(name + QStringLiteral(".zip"));
    if (!writeZip(zip, entries)) {
        Log::warning(QStringLiteral("Zipping report failed"));
        return {};
    }
    return zip;
}

QString freePath(const QString &path)
{
    if (!QFileInfo::exists(path))
        return path;
    const QFileInfo info(path);
    for (int n = 2;; n++) {
        const QString candidate = info.dir().filePath(QStringLiteral("%1 %2.%3").arg(info.completeBaseName()).arg(n).arg(info.suffix()));
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
}

void selectInExplorer(const QString &path)
{
    QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(path)});
}

/// Windows has no dependable way to hand an attachment to whatever email app the user has
/// (Outlook, Mail, Thunderbird, Gmail in a browser…), so: put the report on the Desktop, select it
/// in Explorer and on the clipboard, and open a pre-addressed email asking for it to be attached.
void compose(QWidget *parent)
{
    Log::info(QStringLiteral("User is sending an error report"));
    const QString zip = makeReportZip();
    if (zip.isEmpty()) {
        Log::error(QStringLiteral("Couldn't build the report file; showing the log instead"));
        ErrorReport::revealLog();
        return;
    }
    const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    QString report = zip;
    const QString dest = freePath(QDir(desktop).filePath(QFileInfo(zip).fileName()));
    if (QFile::copy(zip, dest))
        report = dest;

    auto *mime = new QMimeData();
    mime->setUrls({QUrl::fromLocalFile(report)});
    QGuiApplication::clipboard()->setMimeData(mime);

    const QString fileName = QFileInfo(report).fileName();
    const QString body = tr("Attach the report file \"%1\" from your Desktop to this email (drag it in from the Explorer window, or paste: it's on the clipboard).")
                             .arg(fileName)
        + QStringLiteral("\n\n") + tr("Please describe what you were doing when the problem happened:")
        + QStringLiteral("\n\n\n\n———\n") + Diagnostics::systemSummary() + QLatin1Char('\n');
    const QByteArray mailto = QByteArray("mailto:") + Diagnostics::supportAddress
        + "?subject=" + QUrl::toPercentEncoding(reportSubject()) + "&body=" + QUrl::toPercentEncoding(body);
    const QUrl mail = QUrl::fromEncoded(mailto);
    const bool opened = QDesktopServices::openUrl(mail);
    selectInExplorer(report);
    if (opened)
        return;

    Log::warning(QStringLiteral("No app could open a mailto: link"));
    QMessageBox box(QMessageBox::Information, tr("No email app is set up"),
                    tr("The report \"%1\" is on your Desktop. Please email it to %2 from any email service.")
                        .arg(fileName, QString::fromLatin1(Diagnostics::supportAddress)),
                    QMessageBox::NoButton, parent);
    QPushButton *copy = box.addButton(tr("Copy Address"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Ok);
    box.exec();
    if (box.clickedButton() == copy)
        QGuiApplication::clipboard()->setText(QString::fromLatin1(Diagnostics::supportAddress));
}

void saveReport(QWidget *parent)
{
    Log::info(QStringLiteral("User is saving an error report"));
    const QString zip = makeReportZip();
    if (zip.isEmpty()) {
        ErrorReport::revealLog();
        return;
    }
    const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString dest = QFileDialog::getSaveFileName(parent, tr("Save Report"), QDir(desktop).filePath(QFileInfo(zip).fileName()),
                                                      tr("Zip archive (*.zip)"));
    if (dest.isEmpty())
        return;
    QFile::remove(dest);
    if (QFile::copy(zip, dest)) {
        selectInExplorer(dest);
    } else {
        Log::error(QStringLiteral("Couldn't save report to %1").arg(dest));
        QMessageBox::warning(parent, tr("Save Report"), tr("Couldn't save the report there."));
    }
}

} // namespace

// ---------------------------------------------------------------------------------------------

namespace Diagnostics {

void start()
{
    QSettings settings;
    gPreviousAbnormal = settings.value(QLatin1String(kSessionKey), false).toBool();
    settings.setValue(QLatin1String(kSessionKey), true);
    settings.sync();

    Log::info(QStringLiteral("──────── DarnToc started ────────"));
    for (const QString &line : systemSummary().split(QLatin1Char('\n')))
        Log::info(line);
    if (gPreviousAbnormal)
        Log::warning(QStringLiteral("The previous session did not quit normally (crash, ended in Task Manager, or power loss). "
                                    "See the lines above this session for what it was doing."));
    SetUnhandledExceptionFilter(crashHandler);
    startWatchdog();
}

void endSession()
{
    Log::info(QStringLiteral("──────── DarnToc quit normally ────────"));
    QSettings settings;
    settings.setValue(QLatin1String(kSessionKey), false);
    settings.sync();
}

bool previousSessionEndedAbnormally() { return gPreviousAbnormal; }

/// "Parallels International GmbH Parallels ARM Virtual Machine", from the BIOS information.
QString pcModel()
{
    QSettings bios(QStringLiteral("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\BIOS"), QSettings::NativeFormat);
    const QString maker = bios.value(QStringLiteral("SystemManufacturer")).toString().trimmed();
    const QString model = bios.value(QStringLiteral("SystemProductName")).toString().trimmed();
    const QString both = QStringLiteral("%1 %2").arg(maker, model).trimmed();
    return both.isEmpty() ? QStringLiteral("unknown model") : both;
}

QString systemSummary()
{
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    GlobalMemoryStatusEx(&memory);
    const QString sdk = BrawClip::sdkVersion();
    QStringList languages = QLocale::system().uiLanguages();
    while (languages.size() > 3)
        languages.removeLast();
    return QStringLiteral("DarnToc %1 (Windows, Qt %2, %3)\n%4 (kernel %5)\nPC: %6, %7 cores, %8 GB RAM, %9\nBlackmagic RAW SDK: %10\nLanguages: %11")
        .arg(appVersion(), QString::fromLatin1(qVersion()), QSysInfo::buildAbi(),
             QSysInfo::prettyProductName(), QSysInfo::kernelVersion(), pcModel())
        .arg(QThread::idealThreadCount())
        .arg(qRound(double(memory.ullTotalPhys) / 1073741824.0))
        .arg(QSysInfo::currentCpuArchitecture())
        .arg(sdk.isEmpty() ? QStringLiteral("not found") : sdk, languages.join(QStringLiteral(", ")));
}

QString describeFile(const QString &path)
{
    const QFileInfo info(path);
    QStringList parts{QDir::toNativeSeparators(path)};
    if (info.exists())
        parts << QStringLiteral("%1 GB").arg(double(info.isDir() ? DngSequence::size(path) : info.size()) / 1e9, 0, 'f', 2);
    const QStorageInfo storage(path);
    if (storage.isValid()) {
        if (!storage.displayName().isEmpty())
            parts << QStringLiteral("drive \"%1\"").arg(storage.displayName());
        parts << QString::fromLatin1(storage.fileSystemType());
        const UINT type = GetDriveTypeW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(storage.rootPath()).utf16()));
        parts << (type == DRIVE_REMOTE ? QStringLiteral("network") : type == DRIVE_REMOVABLE ? QStringLiteral("removable")
                                                                                            : QStringLiteral("local"));
    }
    return parts.join(QStringLiteral(", "));
}

} // namespace Diagnostics

namespace ErrorReport {

void send(QWidget *parent)
{
    QMessageBox box(QMessageBox::Question, tr("Send Error Report"),
                    tr("DarnToc will create an email to %1 and a report file to attach. The report includes clip file names, "
                       "folder paths, and your PC's model and Windows version. No video is sent.")
                        .arg(QString::fromLatin1(Diagnostics::supportAddress)),
                    QMessageBox::NoButton, parent);
    QPushButton *email = box.addButton(tr("Create Email"), QMessageBox::AcceptRole);
    QPushButton *save = box.addButton(tr("Save Report…"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(email);
    box.exec();
    if (box.clickedButton() == email)
        compose(parent);
    else if (box.clickedButton() == save)
        saveReport(parent);
}

void offerAfterAbnormalExit(QWidget *parent)
{
    if (!Diagnostics::previousSessionEndedAbnormally())
        return;
    QMessageBox box(QMessageBox::Warning, tr("DarnToc didn't quit normally last time"),
                    tr("If it crashed or stopped responding, sending a report helps get it fixed."), QMessageBox::NoButton, parent);
    QPushButton *sendButton = box.addButton(tr("Send Report…"), QMessageBox::AcceptRole);
    box.addButton(tr("Not Now"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() == sendButton)
        send(parent);
}

void revealLog()
{
    if (QFileInfo::exists(Log::filePath()))
        selectInExplorer(Log::filePath());
    else
        QDesktopServices::openUrl(QUrl::fromLocalFile(Log::directory()));
}

} // namespace ErrorReport
