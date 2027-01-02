#include "FileDates.h"

#include <QCheckBox>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

#include <windows.h>

namespace FileDates {

namespace {
/// A CinemaDNG clip's files. Just the path itself for any other clip.
QStringList filesOf(const QString &path, const QStringList &patterns)
{
    if (!QFileInfo(path).isDir())
        return {path};
    QStringList files;
    const QDir folder(path);
    for (const QString &name : folder.entryList(patterns, QDir::Files, QDir::Name))
        if (!name.startsWith(QLatin1String("._")))   // what macOS leaves on exFAT cards
            files << folder.filePath(name);
    return files;
}

/// Applies `change` to each of the clip's files, then to its folder, and reports the first problem.
template <typename Change>
bool forEachFile(const QString &path, QString *error, Change change)
{
    QStringList files = filesOf(path, {QStringLiteral("*.dng"), QStringLiteral("*.wav")});
    if (QFileInfo(path).isDir())
        files << path;
    bool ok = true;
    for (const QString &file : std::as_const(files))
        if (!change(file, ok ? error : nullptr))
            ok = false;
    return ok;
}
}

Dates read(const QString &path)
{
    QFileInfo info(filesOf(path, {QStringLiteral("*.dng")}).value(0, path));
    info.refresh();
    return {info.birthTime(), info.lastModified()};
}

QDateTime futureDate(const QString &path)
{
    const Dates d = read(path);
    QDateTime latest = d.created;
    if (d.modified.isValid() && (!latest.isValid() || d.modified > latest))
        latest = d.modified;
    if (latest.isValid() && latest > QDateTime::currentDateTime().addSecs(toleranceSeconds))
        return latest;
    return {};
}

namespace {
FILETIME toFileTime(const QDateTime &t)
{
    // 100-ns intervals since 1601-01-01 UTC.
    const quint64 ticks = (quint64(t.toMSecsSinceEpoch()) + 11644473600000ULL) * 10000ULL;
    FILETIME ft;
    ft.dwLowDateTime = DWORD(ticks & 0xFFFFFFFF);
    ft.dwHighDateTime = DWORD(ticks >> 32);
    return ft;
}

/// Sets Created and/or Modified (invalid = leave alone). Opens the file for attribute changes only,
/// which works even while the Blackmagic RAW SDK has the clip open for reading.
bool setTimes(const QString &path, const QDateTime &created, const QDateTime &modified, QString *error)
{
    if (!created.isValid() && !modified.isValid())
        return true;
    HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), FILE_WRITE_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, nullptr);   // which folders need
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = qt_error_string(int(GetLastError()));
        return false;
    }
    const FILETIME c = created.isValid() ? toFileTime(created) : FILETIME{};
    const FILETIME m = modified.isValid() ? toFileTime(modified) : FILETIME{};
    const BOOL ok = SetFileTime(file, created.isValid() ? &c : nullptr, nullptr, modified.isValid() ? &m : nullptr);
    if (!ok && error)
        *error = qt_error_string(int(GetLastError()));
    CloseHandle(file);
    return ok != FALSE;
}
}

bool set(const QString &path, const Dates &dates, QString *error) { return setTimes(path, dates.created, dates.modified, error); }

bool correct(const QString &path, const QDateTime &date, QString *error)
{
    const QDateTime limit = QDateTime::currentDateTime().addSecs(toleranceSeconds);
    return forEachFile(path, error, [&](const QString &file, QString *problem) {
        const QFileInfo info(file);
        const Dates d{info.birthTime(), info.lastModified()};
        QDateTime created = d.created, modified = d.modified;
        if (modified.isValid() && modified > limit) modified = date;
        if (created.isValid() && created > limit) created = date;
        if (created.isValid() && modified.isValid() && created > modified) created = modified;
        return setTimes(file, created != d.created ? created : QDateTime(), modified != d.modified ? modified : QDateTime(), problem);
    });
}

bool stamp(const QString &path, const QDateTime &date, QString *error)
{
    return forEachFile(path, error, [&](const QString &file, QString *problem) { return setTimes(file, date, date, problem); });
}

} // namespace FileDates

namespace FileDateFixes {

// Keyed by lower-case path in one map (QSettings treats "/" and "\" in keys as groups).
QDateTime date(const QString &sourcePath)
{
    const QVariantMap all = QSettings().value(QStringLiteral("fileDateFixes")).toMap();
    return all.value(sourcePath.toLower()).toDateTime();
}

void remember(const QDateTime &date, const QString &sourcePath)
{
    QSettings settings;
    QVariantMap all = settings.value(QStringLiteral("fileDateFixes")).toMap();
    all.insert(sourcePath.toLower(), date);
    settings.setValue(QStringLiteral("fileDateFixes"), all);
}

} // namespace FileDateFixes

FileDateDialog::FileDateDialog(const QString &fileName, const QDateTime &fileDate, QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("File date in the future"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    const QLocale locale;
    const QDateTime now = QDateTime::currentDateTime();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 16, 20, 16);
    layout->setSpacing(10);
    auto *title = new QLabel(tr("%1 has a file date in the future").arg(fileName), this);
    QFont bold = title->font();
    bold.setBold(true);
    bold.setPointSizeF(bold.pointSizeF() * 1.1);
    title->setFont(bold);
    auto *text = new QLabel(tr("Its file date is %1, which is later than this PC's clock (%2). This usually means the camera's "
                               "clock was set wrong. DarnToc can change the file date. The timecode and metadata inside the "
                               "clip are not changed.")
                                .arg(locale.toString(fileDate, QLocale::LongFormat), locale.toString(now, QLocale::LongFormat)),
                            this);
    text->setWordWrap(true);

    m_edit = new QDateTimeEdit(now, this);
    m_edit->setCalendarPopup(true);
    m_edit->setMaximumDateTime(now);
    m_edit->setDisplayFormat(locale.dateTimeFormat(QLocale::ShortFormat).contains(QLatin1String("ss"))
                                 ? locale.dateTimeFormat(QLocale::ShortFormat)
                                 : locale.dateFormat(QLocale::ShortFormat) + QStringLiteral(" HH:mm:ss"));
    auto *row = new QHBoxLayout();
    row->addWidget(new QLabel(tr("Correct to:"), this));
    row->addWidget(m_edit);
    row->addStretch(1);

    m_original = new QCheckBox(tr("The original clip"), this);
    m_original->setChecked(true);
    m_trims = new QCheckBox(tr("Trims exported from this clip"), this);
    m_trims->setChecked(true);

    auto *buttons = new QDialogButtonBox(this);
    QPushButton *correct = buttons->addButton(tr("Correct"), QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("Not Now"), QDialogButtonBox::RejectRole);
    correct->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    layout->addWidget(title);
    layout->addWidget(text);
    layout->addLayout(row);
    layout->addWidget(m_original);
    layout->addWidget(m_trims);
    layout->addWidget(buttons);
    setMinimumWidth(460);
}

QDateTime FileDateDialog::date() const { return qMin(m_edit->dateTime(), QDateTime::currentDateTime()); }
bool FileDateDialog::fixOriginal() const { return m_original->isChecked(); }
bool FileDateDialog::fixTrims() const { return m_trims->isChecked(); }
