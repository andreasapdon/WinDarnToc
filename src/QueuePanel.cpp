#include "QueuePanel.h"

#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
QLabel *elidedLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setMinimumWidth(1);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->setToolTip(text);
    return label;
}
}

QueuePanel::QueuePanel(QWidget *parent) : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QHBoxLayout();
    header->setContentsMargins(12, 10, 12, 10);
    auto *title = new QLabel(tr("Export Queue"), this);
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.2);
    titleFont.setBold(true);
    title->setFont(titleFont);
    m_countLabel = new QLabel(this);
    m_countLabel->setForegroundRole(QPalette::PlaceholderText);
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(m_countLabel);
    layout->addLayout(header);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::StyledPanel);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list = new QWidget(scroll);
    m_listLayout = new QVBoxLayout(m_list);
    m_listLayout->setContentsMargins(8, 8, 8, 8);
    m_listLayout->setSpacing(6);
    m_listLayout->addStretch(1);
    scroll->setWidget(m_list);
    layout->addWidget(scroll, 1);

    m_empty = new QWidget(this);
    auto *emptyLayout = new QVBoxLayout(m_empty);
    auto *emptyTitle = new QLabel(tr("No saved ranges yet"), m_empty);
    QFont bold = emptyTitle->font();
    bold.setBold(true);
    emptyTitle->setFont(bold);
    emptyTitle->setAlignment(Qt::AlignCenter);
    auto *emptyText = new QLabel(tr("Set In and Out, then press A (or Add Current Range) to add the range here. "
                                    "Ranges from different clips can be exported together."), m_empty);
    emptyText->setWordWrap(true);
    emptyText->setAlignment(Qt::AlignCenter);
    emptyText->setForegroundRole(QPalette::PlaceholderText);
    emptyLayout->addStretch(1);
    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addWidget(emptyText);
    emptyLayout->addStretch(1);
    m_listLayout->insertWidget(0, m_empty);

    auto *footer = new QVBoxLayout();
    footer->setContentsMargins(12, 10, 12, 12);
    footer->setSpacing(8);
    m_addButton = new QPushButton(style()->standardIcon(QStyle::SP_FileDialogNewFolder), tr("Add Current Range"), this);
    m_addButton->setToolTip(tr("Save the current In–Out range to the queue (A)"));
    m_exportButton = new QPushButton(style()->standardIcon(QStyle::SP_DialogSaveButton), QString(), this);
    m_exportButton->setDefault(true);
    m_exportButton->setToolTip(tr("Export every range not yet exported into one folder, named by its label. "
                                  "Existing files are never overwritten."));
    m_removeExportedButton = new QPushButton(tr("Remove Exported"), this);
    m_removeExportedButton->setToolTip(tr("Remove ranges that have already been exported"));
    m_clearButton = new QPushButton(tr("Clear All"), this);
    m_clearButton->setToolTip(tr("Remove every range from the queue (the clips themselves are untouched)"));
    auto *row = new QHBoxLayout();
    row->addWidget(m_removeExportedButton);
    row->addStretch(1);
    row->addWidget(m_clearButton);
    footer->addWidget(m_addButton);
    footer->addWidget(m_exportButton);
    footer->addLayout(row);
    layout->addLayout(footer);

    connect(m_addButton, &QPushButton::clicked, this, &QueuePanel::addRequested);
    connect(m_exportButton, &QPushButton::clicked, this, &QueuePanel::exportRequested);
    connect(m_removeExportedButton, &QPushButton::clicked, this, &QueuePanel::removeExportedRequested);
    connect(m_clearButton, &QPushButton::clicked, this, &QueuePanel::clearRequested);

    for (QWidget *w : findChildren<QWidget *>())
        w->setFocusPolicy(Qt::NoFocus);
    setMinimumWidth(280);
}

QWidget *QueuePanel::makeRow(const QueueItem &item, bool isCurrentClip)
{
    auto *row = new QFrame(m_list);
    row->setFrameShape(QFrame::StyledPanel);
    auto *v = new QVBoxLayout(row);
    v->setContentsMargins(8, 6, 8, 6);
    v->setSpacing(3);

    auto *top = new QHBoxLayout();
    auto *status = new QLabel(item.exported ? QStringLiteral("✔") : QStringLiteral("○"), row);
    status->setStyleSheet(item.exported ? QStringLiteral("color: #2a9d3a;") : QString());
    status->setToolTip(item.exported ? tr("Exported") : tr("Waiting to export"));
    auto *label = elidedLabel(item.label, row);
    QFont bold = label->font();
    bold.setBold(true);
    label->setFont(bold);
    label->setToolTip(tr("Output file name (.braw is added)"));
    top->addWidget(status);
    top->addWidget(label, 1);
    v->addLayout(top);

    auto *source = elidedLabel(item.sourceName(), row);
    if (!isCurrentClip)
        source->setForegroundRole(QPalette::PlaceholderText);
    v->addWidget(source);

    auto *times = elidedLabel(QStringLiteral("%1 – %2  ·  %3").arg(item.inTimecode, item.outTimecode, item.durationText()), row);
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    times->setFont(mono);
    times->setForegroundRole(QPalette::PlaceholderText);
    v->addWidget(times);

    auto *buttons = new QHBoxLayout();
    const auto button = [row](const QString &text, QStyle::StandardPixmap icon, const QString &tip) {
        auto *b = new QToolButton(row);
        b->setText(text);
        b->setIcon(row->style()->standardIcon(icon));
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setAutoRaise(true);
        b->setToolTip(tip);
        b->setFocusPolicy(Qt::NoFocus);
        return b;
    };
    auto *show = button(tr("Show"), QStyle::SP_ArrowBack, tr("Open this clip and restore this In–Out range"));
    auto *rename = button(tr("Rename"), QStyle::SP_FileDialogDetailedView, tr("Change the exported file's name"));
    auto *remove = button(tr("Remove"), QStyle::SP_TrashIcon, tr("Remove this range from the queue"));
    const QUuid id = item.id;
    connect(show, &QToolButton::clicked, this, [this, id] { emit showRequested(id); });
    connect(rename, &QToolButton::clicked, this, [this, id] { emit renameRequested(id); });
    connect(remove, &QToolButton::clicked, this, [this, id] { emit removeRequested(id); });
    buttons->addWidget(show);
    buttons->addWidget(rename);
    buttons->addStretch(1);
    buttons->addWidget(remove);
    v->addLayout(buttons);
    return row;
}

void QueuePanel::setItems(const QList<QueueItem> &items, const QString &currentClipPath, bool canAdd, bool canExport)
{
    // Rebuild the rows (the queue is short; this keeps things simple).
    while (m_listLayout->count() > 2) {
        QLayoutItem *child = m_listLayout->takeAt(1);
        if (child->widget())
            child->widget()->deleteLater();
        delete child;
    }
    for (int i = 0; i < items.size(); i++)
        m_listLayout->insertWidget(1 + i, makeRow(items[i], items[i].sourcePath.compare(currentClipPath, Qt::CaseInsensitive) == 0));
    m_empty->setVisible(items.isEmpty());

    int pending = 0;
    bool anyExported = false;
    for (const QueueItem &item : items) {
        if (item.exported) anyExported = true;
        else pending++;
    }
    m_countLabel->setText(tr("%1 to export").arg(pending));
    m_exportButton->setText(tr("Export %1 to Folder…").arg(pending));
    m_exportButton->setEnabled(pending > 0 && canExport);
    m_addButton->setEnabled(canAdd);
    m_removeExportedButton->setEnabled(anyExported);
    m_clearButton->setEnabled(!items.isEmpty());
}
