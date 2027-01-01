#include "WrappingRow.h"

#include <QWidget>

#include <algorithm>

namespace {
constexpr int kLineSpacing = 6;
}

WrappingRow::WrappingRow(QWidget *parent) : QLayout(parent)
{
    setContentsMargins(0, 0, 0, 0);
}

WrappingRow::~WrappingRow()
{
    while (QLayoutItem *item = takeAt(0))
        delete item;
}

void WrappingRow::addWidget(QWidget *widget, bool filling)
{
    addChildWidget(widget);
    addItem(new QWidgetItem(widget));
    m_items.last().filling = filling;
}

void WrappingRow::addLayout(QLayout *layout)
{
    addChildLayout(layout);
    addItem(layout);
}

void WrappingRow::addItem(QLayoutItem *item)
{
    m_items.append({item, int(m_apart.size()) - 1, false});
    invalidate();
}

QLayoutItem *WrappingRow::takeAt(int index)
{
    if (index < 0 || index >= m_items.size())
        return nullptr;
    QLayoutItem *item = m_items.takeAt(index).item;
    invalidate();
    return item;
}

void WrappingRow::startGroup(bool apart) { m_apart.append(apart); }

void WrappingRow::setRoomToGrow(QWidget *widget, int room)
{
    if (m_roomToGrow.value(widget) == room)
        return;
    m_roomToGrow.insert(widget, room);
    invalidate();
}

QList<QList<WrappingRow::Item>> WrappingRow::visibleGroups() const
{
    QList<QList<Item>> groups;
    for (const Item &item : m_items) {
        if (item.item->isEmpty())
            continue;
        if (groups.isEmpty() || groups.last().first().group != item.group)
            groups.append(QList<Item>());
        groups.last().append(item);
    }
    return groups;
}

int WrappingRow::itemWidth(const Item &item) const
{
    const int least = item.item->minimumSize().width();
    return item.filling ? least : std::max(item.item->sizeHint().width(), least);
}

int WrappingRow::groupWidth(const QList<Item> &group, bool smallest, bool withRoom) const
{
    int width = spacing() * int(group.size() - 1);
    for (const Item &item : group)
        width += (smallest ? item.item->minimumSize().width() : itemWidth(item))
                 + (withRoom ? m_roomToGrow.value(item.item->widget()) : 0);
    return width;
}

/// Fills each line with as many groups as fit at full size.
QList<WrappingRow::Line> WrappingRow::lines(int width) const
{
    QList<Line> lines;
    int used = 0;
    for (const QList<Item> &group : visibleGroups()) {
        const int wanted = groupWidth(group, false, true);
        if (lines.isEmpty() || used + spacing() + wanted > width) {
            lines.append(Line());
            used = wanted;
        } else {
            used += spacing() + wanted;
        }
        lines.last().groups.append(group);
    }
    return lines;
}

int WrappingRow::lineHeight(const Line &line)
{
    int height = 0;
    for (const QList<Item> &group : line.groups)
        for (const Item &item : group)
            height = std::max({height, item.item->sizeHint().height(), item.item->minimumSize().height()});
    return height;
}

int WrappingRow::heightOf(const QList<Line> &lines) const
{
    int height = kLineSpacing * int(std::max<qsizetype>(lines.size() - 1, 0));
    for (const Line &line : lines)
        height += lineHeight(line);
    return height;
}

int WrappingRow::heightForWidth(int width) const { return heightOf(lines(width)); }

QSize WrappingRow::sizeHint() const
{
    Line all{visibleGroups()};
    int width = spacing() * int(std::max<qsizetype>(all.groups.size() - 1, 0));
    for (const QList<Item> &group : all.groups)
        width += groupWidth(group, false, true);
    return {width, lineHeight(all)};
}

/// As narrow as the widest group, and as high as the lines there are now.
QSize WrappingRow::minimumSize() const
{
    int width = 0;
    for (const QList<Item> &group : visibleGroups())
        width = std::max(width, groupWidth(group, true, true));
    return {width, geometry().isValid() ? heightForWidth(geometry().width()) : sizeHint().height()};
}

void WrappingRow::setGeometry(const QRect &rect)
{
    QLayout::setGeometry(rect);
    const QList<Line> all = lines(rect.width());
    int y = rect.top();
    for (qsizetype n = 0; n < all.size(); n++) {
        const Line &line = all[n];
        const int height = lineHeight(line);

        int used = spacing() * int(line.groups.size() - 1), gaps = 0, filling = 0;
        for (qsizetype g = 0; g < line.groups.size(); g++) {
            used += groupWidth(line.groups[g], false, false);
            gaps += g > 0 && m_apart[line.groups[g].first().group] ? 1 : 0;
            for (const Item &item : line.groups[g])
                filling += item.filling ? 1 : 0;
        }
        const bool squeezed = used > rect.width();   // a group alone on its line, wider than the line
        int spare = std::max(rect.width() - used, 0);

        int x = rect.left();
        // Alone on a later line, a group that was on the right stays there.
        if (n > 0 && gaps == 0 && filling == 0 && m_apart[line.groups.first().first().group])
            x += spare;
        for (qsizetype g = 0; g < line.groups.size(); g++) {
            if (g > 0) {
                x += spacing();
                if (filling == 0 && m_apart[line.groups[g].first().group]) {
                    const int gap = spare / gaps;
                    x += gap;
                    spare -= gap;
                    gaps--;
                }
            }
            for (qsizetype i = 0; i < line.groups[g].size(); i++) {
                const Item &item = line.groups[g][i];
                int width = squeezed ? item.item->minimumSize().width() : itemWidth(item);
                if (item.filling) {
                    const int share = spare / filling;
                    width += share;
                    spare -= share;
                    filling--;
                }
                x += i > 0 ? spacing() : 0;
                item.item->setGeometry(QRect(x, y, width, height));
                x += width;
            }
        }
        y += height + kLineSpacing;
    }

    // The least height has changed with the number of lines. Not from in here, while the window is laying out.
    if (m_lineCount != all.size()) {
        m_lineCount = all.size();
        if (QWidget *bar = parentWidget())
            QMetaObject::invokeMethod(bar, [this] { update(); }, Qt::QueuedConnection);
    }
}
