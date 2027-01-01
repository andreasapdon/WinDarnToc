#pragma once

// A row of buttons that breaks onto more lines when it's too narrow for them at full size, as it is in a
// small window with the export queue open. A QHBoxLayout would instead keep the window wider than the
// screen. On one line it looks the same as a QHBoxLayout with stretches. Port of the Mac WrappingRow.

#include <QHash>
#include <QLayout>
#include <QList>

class WrappingRow : public QLayout
{
public:
    explicit WrappingRow(QWidget *parent);
    ~WrappingRow() override;

    /// A `filling` widget takes whatever room is left on its line, and can shrink to its minimum.
    void addWidget(QWidget *widget, bool filling = false);
    void addLayout(QLayout *layout);
    /// The line can break here. What follows is pushed away from what's before it if `apart`.
    void startGroup(bool apart);
    /// Width the widget may still grow by, so that growing doesn't move the line break.
    void setRoomToGrow(QWidget *widget, int room);

    void addItem(QLayoutItem *item) override;
    int count() const override { return int(m_items.size()); }
    QLayoutItem *itemAt(int index) const override { return index >= 0 && index < m_items.size() ? m_items[index].item : nullptr; }
    QLayoutItem *takeAt(int index) override;
    Qt::Orientations expandingDirections() const override { return Qt::Horizontal; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;
    void setGeometry(const QRect &rect) override;

private:
    struct Item { QLayoutItem *item; int group; bool filling; };
    /// Items that are showing, in the groups that share a line.
    struct Line { QList<QList<Item>> groups; };

    QList<QList<Item>> visibleGroups() const;
    QList<Line> lines(int width) const;
    int itemWidth(const Item &item) const;
    int groupWidth(const QList<Item> &group, bool smallest, bool withRoom) const;
    static int lineHeight(const Line &line);
    int heightOf(const QList<Line> &lines) const;

    QList<Item> m_items;
    QList<bool> m_apart{false};       // for each group, whether it's pushed away from the one before
    QHash<const QWidget *, int> m_roomToGrow;
    qsizetype m_lineCount = 1;
};
