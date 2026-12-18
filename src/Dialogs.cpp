#include "Dialogs.h"

#include "Exporter.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

// ---- Export progress -------------------------------------------------------------------------

ExportProgressDialog::ExportProgressDialog(Exporter *exporter, QWidget *parent)
    : QDialog(parent), m_exporter(exporter)
{
    setWindowTitle(tr("Exporting"));
    setModal(true);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setMinimumWidth(540);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);
    m_title = new QLabel(this);
    QFont titleFont = m_title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.2);
    titleFont.setBold(true);
    m_title->setFont(titleFont);
    m_name = new QLabel(this);
    m_name->setForegroundRole(QPalette::PlaceholderText);
    m_bar = new QProgressBar(this);
    m_bar->setRange(0, 1000);
    m_bar->setTextVisible(false);
    m_status = new QLabel(this);
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    m_status->setFont(mono);
    auto *note = new QLabel(tr("Frames are copied losslessly. Nothing is re-encoded. Each file is checked before it's saved."), this);
    note->setWordWrap(true);
    note->setForegroundRole(QPalette::PlaceholderText);

    m_skip = new QPushButton(tr("Skip This Clip"), this);
    m_skip->setToolTip(tr("Stop this clip and go on to the next. It stays in the queue, not exported."));
    m_cancel = new QPushButton(tr("Cancel Export"), this);
    m_cancel->setToolTip(tr("Stop exporting. The clip in progress is deleted; finished clips are kept. (Esc)"));
    auto *buttons = new QHBoxLayout();
    buttons->addWidget(m_skip);
    buttons->addStretch(1);
    buttons->addWidget(m_cancel);

    layout->addWidget(m_title);
    layout->addWidget(m_name);
    layout->addWidget(m_bar);
    layout->addWidget(m_status);
    layout->addWidget(note);
    layout->addLayout(buttons);

    connect(m_skip, &QPushButton::clicked, m_exporter, &Exporter::skipCurrent);
    connect(m_cancel, &QPushButton::clicked, m_exporter, &Exporter::cancel);
    connect(m_exporter, &Exporter::progressChanged, this, &ExportProgressDialog::refresh);
    // Tick once a second so elapsed/remaining move even between progress updates.
    connect(&m_tick, &QTimer::timeout, this, &ExportProgressDialog::refresh);
    m_tick.start(1000);
    refresh();
}

void ExportProgressDialog::reject()
{
    m_exporter->cancel();   // the dialog closes when the run finishes
}

void ExportProgressDialog::refresh()
{
    if (m_exporter->jobTotal() > 1) {
        m_title->setText(tr("Exporting clip %1 of %2").arg(m_exporter->jobIndex()).arg(m_exporter->jobTotal()));
        m_name->setText(m_exporter->currentName());
        m_name->show();
    } else {
        m_title->setText(tr("Exporting %1").arg(m_exporter->currentName()));
        m_name->hide();
    }
    m_bar->setValue(int(m_exporter->progress() * 1000));
    m_status->setText(m_exporter->statusLine());
    m_skip->setVisible(m_exporter->jobTotal() > 1);
    m_skip->setEnabled(m_exporter->canSkip());
    m_cancel->setEnabled(!m_exporter->isCancelling());
    m_cancel->setText(m_exporter->isCancelling() ? tr("Cancelling…") : tr("Cancel Export"));
}

// ---- Space check -----------------------------------------------------------------------------

SpaceCheckDialog::SpaceCheckDialog(const QString &folder, qint64 freeBytes, const QList<QueueItem> &items, QWidget *parent)
    : QDialog(parent), m_free(freeBytes), m_items(items)
{
    setWindowTitle(tr("Not enough space"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setMinimumWidth(560);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);

    auto *title = new QLabel(tr("Not enough space on this drive"), this);
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.2);
    titleFont.setBold(true);
    title->setFont(titleFont);
    auto *subtitle = new QLabel(tr("%1 is free in %2. Untick clips until the batch fits. Unticked clips stay in the queue.")
                                    .arg(Exporter::gigabytes(freeBytes), QDir(folder).dirName()), this);
    subtitle->setWordWrap(true);
    subtitle->setForegroundRole(QPalette::PlaceholderText);

    m_list = new QListWidget(this);
    m_list->setMinimumHeight(200);
    for (const QueueItem &item : items) {
        auto *row = new QListWidgetItem(QStringLiteral("%1    %2\n%3  ·  %4").arg(item.label, Exporter::gigabytes(item.expectedBytes()),
                                                                                  item.sourceName(), item.durationText()), m_list);
        row->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
        row->setCheckState(Qt::Checked);
    }
    connect(m_list, &QListWidget::itemChanged, this, &SpaceCheckDialog::refresh);

    m_total = new QLabel(this);
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    m_total->setFont(mono);
    auto *note = new QLabel(tr("Sizes are estimates and include a small safety margin."), this);
    note->setForegroundRole(QPalette::PlaceholderText);

    auto *another = new QPushButton(tr("Choose Another Folder…"), this);
    auto *cancel = new QPushButton(tr("Cancel"), this);
    m_export = new QPushButton(this);
    m_export->setDefault(true);
    connect(another, &QPushButton::clicked, this, [this] { m_chooseAnother = true; reject(); });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_export, &QPushButton::clicked, this, &QDialog::accept);
    auto *buttons = new QHBoxLayout();
    buttons->addWidget(another);
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(m_export);

    layout->addWidget(title);
    layout->addWidget(subtitle);
    layout->addWidget(m_list, 1);
    layout->addWidget(m_total);
    layout->addWidget(note);
    layout->addLayout(buttons);
    refresh();
}

QList<QueueItem> SpaceCheckDialog::includedItems() const
{
    QList<QueueItem> out;
    for (int i = 0; i < m_items.size(); i++)
        if (m_list->item(i)->checkState() == Qt::Checked)
            out << m_items[i];
    return out;
}

qint64 SpaceCheckDialog::neededBytes() const
{
    qint64 total = 0;
    for (const QueueItem &item : includedItems())
        total += item.expectedBytes();
    return Exporter::spaceNeeded(total);
}

void SpaceCheckDialog::refresh()
{
    const int count = includedItems().size();
    const qint64 needed = neededBytes();
    const bool fits = needed <= m_free;
    m_total->setText(QStringLiteral("%1  %2").arg(fits ? QStringLiteral("✔") : QStringLiteral("⚠"),
        tr("Ticked: about %1 needed of %2 free").arg(Exporter::gigabytes(needed), Exporter::gigabytes(m_free))));
    m_total->setStyleSheet(fits ? QStringLiteral("color: #2a9d3a;") : QStringLiteral("color: #d98000;"));
    m_export->setText(tr("Export %1").arg(count));
    m_export->setEnabled(fits && count > 0);
}
