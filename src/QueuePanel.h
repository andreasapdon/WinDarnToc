#pragma once

// The export queue: saved ranges from any clip, exported together into one folder.
// Port of the Mac QueuePanel. Shown in a dock on the right, or on the left (View menu).

#include "Queue.h"

#include <QWidget>

class QLabel;
class QPushButton;
class QVBoxLayout;

class QueuePanel : public QWidget
{
    Q_OBJECT
public:
    explicit QueuePanel(QWidget *parent = nullptr);

    void setItems(const QList<QueueItem> &items, const QString &currentClipPath, bool canAdd, bool canExport);

signals:
    void addRequested();
    void exportRequested();
    void removeExportedRequested();
    void clearRequested();
    void showRequested(const QUuid &id);
    void renameRequested(const QUuid &id);
    void removeRequested(const QUuid &id);

private:
    QWidget *makeRow(const QueueItem &item, bool isCurrentClip);

    QLabel *m_countLabel = nullptr;
    QWidget *m_list = nullptr;
    QVBoxLayout *m_listLayout = nullptr;
    QWidget *m_empty = nullptr;
    QPushButton *m_addButton = nullptr;
    QPushButton *m_exportButton = nullptr;
    QPushButton *m_removeExportedButton = nullptr;
    QPushButton *m_clearButton = nullptr;
};
