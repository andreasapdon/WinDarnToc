#pragma once

#include "Queue.h"

#include <QDialog>
#include <QSet>
#include <QTimer>
#include <QUuid>

class Exporter;
class QLabel;
class QProgressBar;
class QPushButton;
class QListWidget;

/// Progress while exporting, with Skip This Clip (batches) and Cancel Export. Port of ExportProgressSheet.
class ExportProgressDialog : public QDialog
{
    Q_OBJECT
public:
    ExportProgressDialog(Exporter *exporter, QWidget *parent);

protected:
    void reject() override;   // Esc / close = Cancel Export

private:
    void refresh();

    Exporter *m_exporter;
    QLabel *m_title;
    QLabel *m_name;
    QProgressBar *m_bar;
    QLabel *m_status;
    QPushButton *m_skip;
    QPushButton *m_cancel;
    QTimer m_tick;
};

/// Shown when a queue export won't fit on the chosen drive: untick entries until it does.
/// Unticked entries aren't removed; they stay in the queue. Port of SpaceCheckSheet.
class SpaceCheckDialog : public QDialog
{
    Q_OBJECT
public:
    SpaceCheckDialog(const QString &folder, qint64 freeBytes, const QList<QueueItem> &items, QWidget *parent);

    QList<QueueItem> includedItems() const;
    bool chooseAnotherFolder() const { return m_chooseAnother; }

private:
    void refresh();
    qint64 neededBytes() const;

    qint64 m_free;
    QList<QueueItem> m_items;
    QListWidget *m_list;
    QLabel *m_total;
    QPushButton *m_export;
    bool m_chooseAnother = false;
};
