#include "FlowLayout.h"

#include <QHBoxLayout>
#include <QStyle>
#include <QWidget>
#include <algorithm>

FlowLayout::FlowLayout(QWidget* parent, int spacing) : QLayout(parent), spacing_(spacing) { setContentsMargins(0, 0, 0, 0); }

FlowLayout::~FlowLayout() {
    while (QLayoutItem* item = takeAt(0)) delete item;
}

void FlowLayout::addItem(QLayoutItem* item) { items_.append(item); }

void FlowLayout::addPair(QWidget* label, QWidget* field) {
    auto* pair = new QHBoxLayout;
    pair->setSpacing(4);
    pair->addWidget(label);
    pair->addWidget(field);
    addChildLayout(pair);
    addItem(pair);
}

void FlowLayout::addFilling(QWidget* w, int stretch, int wants) {
    addWidget(w);
    stretch_.append(stretch);
    wants_.append(wants);
}

QLayoutItem* FlowLayout::takeAt(int index) {
    if (index < 0 || index >= items_.size()) return nullptr;
    if (index < stretch_.size()) {
        stretch_.removeAt(index);
        wants_.removeAt(index);
    }
    return items_.takeAt(index);
}

QSize FlowLayout::minimumSize() const {
    // As narrow as the widest item: the rest wrap.
    QSize size;
    for (const QLayoutItem* item : items_)
        if (!item->isEmpty()) size = size.expandedTo(item->minimumSize());
    const QMargins m = contentsMargins();
    return size + QSize(m.left() + m.right(), m.top() + m.bottom());
}

QSize FlowLayout::sizeHint() const {
    // Everything on one row.
    int w = 0, h = 0, n = 0;
    for (const QLayoutItem* item : items_) {
        if (item->isEmpty()) continue;
        w += item->sizeHint().width() + (n++ ? gap(QStyle::PM_LayoutHorizontalSpacing) : 0);
        h = std::max(h, item->sizeHint().height());
    }
    const QMargins m = contentsMargins();
    return QSize(w + m.left() + m.right(), h + m.top() + m.bottom());
}

void FlowLayout::setGeometry(const QRect& rect) {
    QLayout::setGeometry(rect);
    arrange(rect, false);
}

int FlowLayout::gap(QStyle::PixelMetric metric) const {
    if (spacing_ >= 0) return spacing_;
    const QWidget* w = parentWidget();
    if (!w) return 6;
    const int s = w->style()->pixelMetric(metric, nullptr, w);
    return s >= 0 ? s : 6;
}

int FlowLayout::arrange(const QRect& rect, bool measureOnly) const {
    const QMargins m = contentsMargins();
    const QRect area = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
    if (!stretch_.isEmpty()) return fill(area, measureOnly) - rect.y() + m.bottom();
    const int dx = gap(QStyle::PM_LayoutHorizontalSpacing), dy = gap(QStyle::PM_LayoutVerticalSpacing);
    const Qt::LayoutDirection reads = parentWidget() ? parentWidget()->layoutDirection() : Qt::LeftToRight;
    int x = area.x(), y = area.y(), row = 0;
    QList<std::pair<QLayoutItem*, QRect>> line;
    // Each row's widgets are centred on it, and run from the right in a language written right to left.
    auto endRow = [&] {
        if (!measureOnly)
            for (auto& [item, at] : line)
                item->setGeometry(QStyle::visualRect(reads, area, at.translated(0, (row - at.height()) / 2)));
        line.clear();
    };
    for (QLayoutItem* item : items_) {
        if (item->isEmpty()) continue;
        QSize s = item->sizeHint();
        if (s.width() > area.width()) s.setWidth(std::max(area.width(), item->minimumSize().width()));  // (a wide box in a narrow panel)
        if (x > area.x() && x + s.width() > area.right() + 1) {  // no room left on this row
            endRow();
            x = area.x();
            y += row + dy;
            row = 0;
        }
        line.append({item, QRect(QPoint(x, y), s)});
        x += s.width() + dx;
        row = std::max(row, s.height());
    }
    endRow();
    return y + row - rect.y() + m.bottom();
}

int FlowLayout::fill(const QRect& area, bool measureOnly) const {
    const int dx = gap(QStyle::PM_LayoutHorizontalSpacing), dy = gap(QStyle::PM_LayoutVerticalSpacing);
    struct Row {
        QList<int> items;
        int width = 0, height = 0, stretch = 0;
    };
    QList<Row> rows;
    int tall = 0;
    for (int i = 0; i < items_.size(); ++i) {
        if (items_[i]->isEmpty()) continue;
        const QSize s = items_[i]->minimumSize();
        if (rows.isEmpty() || rows.back().width + dx + s.width() > area.width()) rows.append(Row{});
        Row& row = rows.back();
        row.width += s.width() + (row.items.isEmpty() ? 0 : dx);
        row.height = std::max(row.height, s.height());
        row.stretch += stretch_.value(i, 1);
        row.items.append(i);
    }
    // Each row's items share what is left of its width; one whose own contents wrap may need more height at its width.
    QList<int> widths(items_.size(), 0);
    for (Row& row : rows) {
        int left = std::max(0, area.width() - row.width), parts = row.stretch;
        for (int i : row.items) {
            const int least = items_[i]->minimumSize().width(), first = std::clamp(wants_.value(i) - least, 0, left);
            widths[i] = least + first;
            left -= first;
        }
        for (int i : row.items) {
            const int part = stretch_.value(i, 1), more = parts > 0 ? left * part / parts : 0;
            widths[i] = std::min(widths[i] + more, area.width());
            left -= more;
            parts -= part;
            const QLayout* inside = items_[i]->widget() ? items_[i]->widget()->layout() : nullptr;
            if (inside && inside->hasHeightForWidth()) row.height = std::max(row.height, inside->totalMinimumHeightForWidth(widths[i]));
        }
        tall += row.height;
    }
    if (!rows.isEmpty()) tall += dy * int(rows.size() - 1);
    if (measureOnly) return area.y() + tall;
    const Qt::LayoutDirection reads = parentWidget() ? parentWidget()->layoutDirection() : Qt::LeftToRight;
    const int spare = rows.isEmpty() ? 0 : std::max(0, area.height() - tall) / int(rows.size());
    int y = area.y();
    for (const Row& row : rows) {
        int x = area.x();
        for (int i : row.items) {
            items_[i]->setGeometry(QStyle::visualRect(reads, area, QRect(x, y, widths[i], row.height + spare)));
            x += widths[i] + dx;
        }
        y += row.height + spare + dy;
    }
    return y - dy;
}
