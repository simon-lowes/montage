#include "OverflowBar.h"

#include <QApplication>
#include <QEvent>
#include <QFrame>
#include <QMouseEvent>
#include <QScreen>
#include <QScopedValueRollback>
#include <QStyle>
#include <QToolButton>
#include <algorithm>

#include "FlowLayout.h"

namespace montage {

OverflowBar::OverflowBar(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    panel_ = new QFrame(this, Qt::Popup);
    panel_->setObjectName(QStringLiteral("moreControlsPanel"));
    panel_->setFrameShape(QFrame::StyledPanel);
    panel_->setWindowTitle(tr("More controls"));
    panel_->installEventFilter(this);
    panelRows_ = new FlowLayout(panel_, 4);
    panelRows_->setContentsMargins(6, 6, 6, 6);
    more_ = new QToolButton(this);
    more_->setObjectName(QStringLiteral("moreControls"));
    more_->setText(QStringLiteral("»"));
    more_->setAutoRaise(true);
    more_->setAccessibleName(tr("More controls"));
    more_->setToolTip(tr("The controls this panel is too narrow to show"));
    more_->hide();
    connect(more_, &QToolButton::clicked, this, &OverflowBar::openMore);
}

void OverflowBar::add(QWidget* w, int givesWay) {
    const bool hidden = w->isHidden() && w->testAttribute(Qt::WA_WState_ExplicitShowHide);
    if (w->parentWidget() != this) w->setParent(this);
    w->setVisible(!hidden);
    items_.push_back({w, givesWay, 0, false, false});
    updateGeometry();
    // (reached by Tab in the order shown, the "»" last)
    QWidget::setTabOrder(w, more_);
}

void OverflowBar::addSpace(int px) { items_.push_back({nullptr, 0, px, false, false}); }

void OverflowBar::addStretch() { items_.push_back({nullptr, 0, 0, true, false}); }

void OverflowBar::setGap(int px) {
    gap_ = px;
    updateGeometry();
}

bool OverflowBar::overflowing() const {
    return std::any_of(items_.begin(), items_.end(), [](const Item& i) { return i.aside; });
}

bool OverflowBar::isAside(const QWidget* w) const {
    return std::any_of(items_.begin(), items_.end(), [w](const Item& i) { return i.widget == w && i.aside; });
}

// A control hidden by what it is for (a badge) takes no room, unless its place is kept.
bool OverflowBar::takesRoom(const QWidget* w) { return !w->isHidden() || w->sizePolicy().retainSizeWhenHidden(); }

QSize OverflowBar::sizeOf(const QWidget* w) {
    return w->sizeHint().expandedTo(w->minimumSizeHint()).boundedTo(w->maximumSize()).expandedTo(w->minimumSize());
}

int OverflowBar::highest() const {
    int n = 0;
    for (const Item& i : items_) n = std::max(n, i.givesWay);
    return n;
}

bool OverflowBar::anyAside(int level) const {
    return std::any_of(items_.begin(), items_.end(),
                       [level](const Item& i) { return i.widget && i.givesWay > level && !i.widget->isHidden(); });
}

int OverflowBar::widthKeeping(int level, bool withMore) const {
    int w = 0, n = 0;
    for (const Item& i : items_) {
        if (!i.widget) {
            w += i.space;
            continue;
        }
        if (i.givesWay > level || !takesRoom(i.widget)) continue;
        w += sizeOf(i.widget).width();
        ++n;
    }
    if (withMore) w += more_->sizeHint().width(), ++n;
    return w + std::max(0, n - 1) * gap_;
}

QSize OverflowBar::sizeHint() const {
    int h = 0;
    for (const Item& i : items_)
        if (i.widget && takesRoom(i.widget)) h = std::max(h, sizeOf(i.widget).height());
    return {widthKeeping(highest(), false), h};
}

QSize OverflowBar::minimumSizeHint() const { return {std::min(widthKeeping(0, anyAside(0)), sizeHint().width()), sizeHint().height()}; }

void OverflowBar::setAside(Item& i, bool aside) {
    if (i.aside == aside) return;
    i.aside = aside;
    // (moved with its own shown or hidden state, which its owner may change wherever it is)
    const bool hidden = i.widget->isHidden();
    if (aside) {
        i.widget->setParent(panel_);
        panelRows_->addWidget(i.widget);
    } else {
        panelRows_->removeWidget(i.widget);
        i.widget->setParent(this);
    }
    i.widget->setVisible(!hidden);
}

void OverflowBar::arrange() {
    if (arranging_) return;
    const QScopedValueRollback<bool> guard(arranging_, true);
    int level = highest();
    while (level > 0 && widthKeeping(level, anyAside(level)) > width()) --level;
    bool moved = false;
    for (Item& i : items_)
        if (i.widget && i.aside != (i.givesWay > level)) {
            setAside(i, i.givesWay > level);
            moved = true;
        }
    if (moved) {
        // (in the order of the row, for the eye and for Tab)
        QWidget* last = nullptr;
        for (Item& i : items_) {
            if (!i.widget) continue;
            if (i.aside) {
                panelRows_->removeWidget(i.widget);
                panelRows_->addWidget(i.widget);
                continue;
            }
            if (last) QWidget::setTabOrder(last, i.widget);
            last = i.widget;
        }
        if (last) QWidget::setTabOrder(last, more_);
    }
    const bool more = anyAside(level);
    if (more_->isHidden() == more) more_->setVisible(more);
    if (!more && panel_->isVisible()) panel_->hide();
    int stretches = 0;
    for (const Item& i : items_) stretches += i.stretch;
    const int spare = std::max(0, width() - widthKeeping(level, more));
    int x = 0, seen = 0, used = 0;
    auto put = [&](QWidget* w) {
        const QSize s = sizeOf(w);
        const QRect at(x, (height() - s.height()) / 2, s.width(), s.height());
        w->setGeometry(QStyle::visualRect(layoutDirection(), rect(), at));
        x += s.width() + gap_;
    };
    for (const Item& i : items_) {
        if (i.stretch) {
            ++seen;
            const int upTo = spare * seen / stretches;
            x += upTo - used;
            used = upTo;
        } else if (!i.widget) {
            x += i.space;
        } else if (!i.aside && takesRoom(i.widget)) {
            put(i.widget);
        }
    }
    if (more) put(more_);
}

void OverflowBar::openMore() {
    if (!overflowing()) return;
    panel_->setLayoutDirection(layoutDirection());
    panel_->ensurePolished();
    const QMargins frame = panel_->contentsMargins();  // (the rows are laid out inside the panel's frame)
    const int across = frame.left() + frame.right();
    const QSize all = panelRows_->sizeHint();
    const QScreen* on = screen();
    const QRect room = on ? on->availableGeometry() : QRect(0, 0, 1280, 720);
    const int w = std::min({std::max(all.width() + across, 120), 360, room.width()});
    const QSize size(w, panelRows_->heightForWidth(w - across) + frame.top() + frame.bottom());
    // Above the row when there is no room beneath it (a monitor's is near the middle of the window).
    const QPoint below = mapToGlobal(QPoint(0, height()));
    const QRect button(more_->mapToGlobal(QPoint(0, 0)), more_->size());
    const int x = std::clamp(isRightToLeft() ? button.left() : button.right() + 1 - w, room.left(), std::max(room.left(), room.right() + 1 - w));
    const int y = below.y() + size.height() <= room.bottom() + 1 ? below.y() : button.top() - size.height();
    panel_->setGeometry(QRect(QPoint(x, y), size));
    panel_->show();
    for (const Item& i : items_)
        if (i.aside && !i.widget->isHidden() && i.widget->isEnabled() && i.widget->focusPolicy() != Qt::NoFocus) {
            i.widget->setFocus(Qt::PopupFocusReason);
            break;
        }
}

bool OverflowBar::event(QEvent* e) {
    switch (e->type()) {
        case QEvent::LayoutRequest:
        case QEvent::LayoutDirectionChange:
        case QEvent::StyleChange:
        case QEvent::FontChange:
        case QEvent::Show:
            if (!arranging_) {
                updateGeometry();
                arrange();
            }
            break;
        default: break;
    }
    return QWidget::event(e);
}

// Pressing "»" with the panel open closes it: the press that closes a popup would otherwise be given to the button too,
// and open it again.
bool OverflowBar::eventFilter(QObject* watched, QEvent* e) {
    if (watched == panel_ && e->type() == QEvent::MouseButtonPress) {
        const QPoint at = static_cast<QMouseEvent*>(e)->globalPosition().toPoint();
        if (QRect(more_->mapToGlobal(QPoint(0, 0)), more_->size()).contains(at)) panel_->setAttribute(Qt::WA_NoMouseReplay);
    }
    return QWidget::eventFilter(watched, e);
}

void OverflowBar::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    arrange();
}

}  // namespace montage
