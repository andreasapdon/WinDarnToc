#pragma once

// Diagnostics and error reports. Port of the Mac Diagnostics.swift:
// session tracking (did the last run quit normally?), a hang watchdog, crash dumps,
// and "Send Error Report…" which zips the logs and opens an email to app support.

#include <QString>

class QWidget;

namespace Diagnostics {
constexpr const char *supportAddress = "app.support@andrewrees.com.au";

/// Call once, as early as possible in the GUI process (after QApplication exists).
void start();
/// Call when quitting normally.
void endSession();
bool previousSessionEndedAbnormally();

/// DarnToc version, Windows version, PC, CPU, RAM, SDK version, languages.
QString systemSummary();
/// "path, 538.21 GB, NTFS, local drive". Can be slow on network drives: call off the GUI thread.
QString describeFile(const QString &path);
}

namespace ErrorReport {
/// Asks first, then makes a .zip report (logs + recent crash dumps) and an email to app support.
void send(QWidget *parent);
/// Offered at launch when the last session crashed or was ended in Task Manager.
void offerAfterAbnormalExit(QWidget *parent);
/// Opens Explorer at the log file.
void revealLog();
}
