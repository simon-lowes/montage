// Montage — every dialog fits the screen it opens on.
#include "DialogFit.h"

#include <QAbstractButton>
#include <QApplication>
#include <QBoxLayout>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <algorithm>

#include "FittedScroll.h"

namespace montage::dialogfit {

namespace {

QSize gRoom;
constexpr int kPageWidth = 760;  // what a dialog whose long lines had to wrap is given
const char kScrolled[] = "montageRowsScroll";

// Qt's own dialogs (files, colours, messages, progress) fit themselves; a question's one line can still be too long.
bool ours(const QDialog* d) {
    return !d->inherits("QFileDialog") && !d->inherits("QMessageBox") && !d->inherits("QProgressDialog") && !d->inherits("QColorDialog") &&
           !d->inherits("QFontDialog") && !d->inherits("QErrorMessage") && !d->inherits("QAbstractPrintDialog");
}

// Whether a row of a dialog is its buttons: a button box, or a line of push buttons and what is said beside them.
bool isButtonRow(QLayoutItem* item) {
    if (qobject_cast<QDialogButtonBox*>(item->widget())) return true;
    auto* row = qobject_cast<QHBoxLayout*>(item->layout());
    if (!row) return false;
    int buttons = 0;
    for (int i = 0; i < row->count(); ++i) {
        QLayoutItem* it = row->itemAt(i);
        if (it->spacerItem()) continue;
        if (qobject_cast<QPushButton*>(it->widget()) || qobject_cast<QDialogButtonBox*>(it->widget())) ++buttons;
        else if (!qobject_cast<QLabel*>(it->widget())) return false;
    }
    return buttons > 0;
}

// Lets what is too wide be narrower: long lines of text wrap, a form's fields go under labels they have no room beside,
// and a list of choices no longer asks for the width of its longest one.
void narrow(QDialog* d, int width) {
    for (QLabel* l : d->findChildren<QLabel*>())
        if (!l->wordWrap() && l->window() == d && l->sizeHint().width() > width / 3 && l->text().contains(QLatin1Char(' '))) {
            l->setWordWrap(true);
            // (as wide as its row, not as narrow as it would like to be)
            QSizePolicy across = l->sizePolicy();
            across.setHorizontalPolicy(QSizePolicy::Expanding);
            l->setSizePolicy(across);
        }
    for (QComboBox* c : d->findChildren<QComboBox*>())
        if (c->window() == d && c->minimumSizeHint().width() > width / 3) {
            c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            c->setMinimumContentsLength(std::max(c->minimumContentsLength(), 24));
        }
    for (QFormLayout* f : d->findChildren<QFormLayout*>()) f->setRowWrapPolicy(QFormLayout::WrapLongRows);
    for (QLayout* l : d->findChildren<QLayout*>()) l->invalidate();
    // (the least size the layout gave the dialog goes with the texts that asked for it)
    if (d->layout()) d->layout()->invalidate(), d->layout()->activate();
}

// A group's heading counted into how wide the group must be (Qt leaves out what the theme puts before it).
void headingsInFull(QDialog* d, int room) {
    for (QGroupBox* g : d->findChildren<QGroupBox*>()) {
        const int need = g->fontMetrics().horizontalAdvance(g->title()) + (g->isCheckable() ? 48 : 28);
        // (a least width that is set stands instead of what its rows ask for, so it is set only where the heading asks more)
        if (g->title().isEmpty() || need <= std::max(g->minimumWidth(), g->minimumSizeHint().width())) continue;
        if (need < room - 60) g->setMinimumWidth(need);
        else if (g->toolTip().isEmpty()) g->setToolTip(g->title());
    }
}

// The dialog's rows in a scroll area, its buttons (and a progress bar just above them) beneath it.
void putInScroll(QDialog* d) {
    QLayout* rows = d->layout();
    const QPointer<QWidget> focus = d->focusWidget();
    // (what a layout set as the dialog's limits, or a size fixed for a larger screen, no longer holds)
    d->setMinimumSize(0, 0);
    d->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    rows->setSizeConstraint(QLayout::SetDefaultConstraint);

    // What stays outside, the lowest last.
    std::vector<QLayoutItem*> kept;
    std::vector<QWidget*> keptWidgets;  // (a button box in a form or a grid: its row there is left empty)
    if (auto* box = qobject_cast<QBoxLayout*>(rows); box && box->direction() == QBoxLayout::TopToBottom) {
        int last = box->count() - 1;
        while (last >= 0 && isButtonRow(box->itemAt(last))) kept.insert(kept.begin(), box->takeAt(last--));
        if (!kept.empty())
            while (last >= 0 && qobject_cast<QProgressBar*>(box->itemAt(last)->widget())) kept.insert(kept.begin(), box->takeAt(last--));
    }
    if (kept.empty())
        for (QDialogButtonBox* b : d->findChildren<QDialogButtonBox*>(QString(), Qt::FindDirectChildrenOnly)) {
            rows->removeWidget(b);
            keptWidgets.push_back(b);
        }

    auto* inside = new QWidget(d);
    auto* scroll = new FittedScroll(inside, d);
    scroll->setObjectName(QStringLiteral("dialogRows"));
    scroll->setFocusPolicy(Qt::NoFocus);  // (its controls take the keyboard, and it follows them)
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    const QMargins margins = rows->contentsMargins();
    const int spacing = std::max(rows->spacing(), 0);
    inside->setLayout(rows);  // (its widgets with it)
    rows->setContentsMargins(0, 0, 0, 0);
    auto* outer = new QVBoxLayout(d);
    outer->setContentsMargins(margins);
    outer->setSpacing(spacing);
    outer->addWidget(scroll, 1);
    for (QLayoutItem* it : kept) {
        if (it->layout()) outer->addLayout(it->layout());
        else outer->addItem(it);
    }
    for (QWidget* w : keptWidgets) outer->addWidget(w);
    d->setProperty(kScrolled, true);
    scroll->show();
    if (focus) focus->setFocus();
}

class Fitter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override {
        const QEvent::Type t = e->type();
        if (t != QEvent::Show && t != QEvent::LayoutRequest) return false;
        if (t == QEvent::Show && e->spontaneous()) return false;
        auto* d = qobject_cast<QDialog*>(o);
        // (contents that change under a dialog in use are looked at too, those of one not yet shown as it is)
        if (d && d->isWindow() && d->layout() && (t == QEvent::Show || d->isVisible()) && !busy_ && ours(d)) {
            busy_ = true;
            const bool sized = d->testAttribute(Qt::WA_Resized);
            if (t == QEvent::Show) headingsInFull(d, roomFor(d).width());
            // (Qt opens a dialog at two thirds of the screen at most: one nobody has sized takes the room there is)
            if (const int whole = std::min(d->sizeHint().height(), roomFor(d).height()); t == QEvent::Show && !sized && whole > d->height())
                d->resize(d->width(), whole);
            fit(d);
            // (pages of its own that scroll up and down: wide enough that they do not scroll sideways too)
            // (looked at again once wider: a scroll bar comes and goes with how the rows wrap)
            for (int i = 0; i < 3 && t == QEvent::Show; ++i)
                if (const int more = std::min(rowsCutBy(d), roomFor(d).width() - d->width()); more > 0) d->resize(d->width() + more, d->height());
                else break;
            // (its rows measured again once it is up: the theme's fonts and spacing are theirs only then)
            if (t == QEvent::Show && !sized)
                QTimer::singleShot(0, d, [d] {
                    if (const int whole = std::min(d->sizeHint().height(), roomFor(d).height()); d->isVisible() && whole > d->height()) d->resize(d->width(), whole);
                });
            busy_ = false;
        }
        return false;
    }

private:
    bool busy_ = false;
};

}  // namespace

void install() {
    static QPointer<Fitter> fitter;
    if (!fitter && qApp) qApp->installEventFilter(fitter = new Fitter(qApp));
}

void setRoom(const QSize& room) { gRoom = room; }

QSize roomFor(const QWidget* dialog) {
    if (!gRoom.isEmpty()) return gRoom;
    const QScreen* on = dialog && dialog->screen() ? dialog->screen() : QGuiApplication::primaryScreen();
    if (!on) return QSize(1240, 620);
    // (a title bar and borders, which are not known before the window is up, as the style draws them for a window inside
    // another)
    const int title = std::max(28, dialog->style()->pixelMetric(QStyle::PM_TitleBarHeight, nullptr, dialog) + 4);
    return (on->availableGeometry().size() - QSize(8, title + 8)).expandedTo(QSize(320, 240));
}

QSize leastSize(const QDialog* d) {
    const QLayout* l = d->layout();
    if (!l) return d->minimumSize();
    QSize least = l->totalMinimumSize().expandedTo(d->minimumSize());
    // (texts that wrap: how tall they are at the width the dialog has)
    if (l->hasHeightForWidth()) {
        const int width = std::clamp(d->width(), least.width(), std::max(least.width(), roomFor(d).width()));
        least.setHeight(std::max(d->minimumSize().height(), l->totalMinimumHeightForWidth(width)));
    }
    return least;
}

bool fit(QDialog* d) {
    const QSize room = roomFor(d);
    if (d->layout() && !scrolled(d)) {
        QSize least = leastSize(d);
        if (least.width() > room.width()) {
            narrow(d, room.width());
            // As wide as a page of text, and as tall as that makes it.
            d->resize(std::clamp(kPageWidth, std::min(d->layout()->totalMinimumSize().width(), room.width()), room.width()), d->height());
            least = leastSize(d);
            if (least.height() <= room.height() && least.width() <= room.width()) d->resize(d->width(), std::max(least.height(), std::min(d->sizeHint().height(), room.height())));
        }
        if (least.height() > room.height() || least.width() > room.width()) {
            const int wanted = std::max(d->width(), least.width());
            putInScroll(d);
            const int bar = d->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, d);
            d->resize(std::min(wanted + bar, room.width()), std::min(std::max(least.height(), d->height()), room.height()));
            return true;
        }
        // (one opened shorter than its wrapped texts need at its width: as tall as they do)
        if (d->height() < least.height()) d->resize(d->width(), least.height());
    }
    if (const QSize least = d->minimumSize(); least.width() > room.width() || least.height() > room.height()) d->setMinimumSize(least.boundedTo(room));
    if (const QSize now = d->size(); now.width() > room.width() || now.height() > room.height()) d->resize(now.boundedTo(room));
    return false;
}

int rowsCutBy(const QDialog* d) {
    if (d->layout()) d->layout()->activate();
    int most = 0;
    for (const QScrollArea* a : d->findChildren<const QScrollArea*>()) {
        if (a->window() != d || !a->widget() || !a->widgetResizable()) continue;
        // (on a page not shown it has no size of its own yet: the pages' is what it will have)
        const auto* pages = qobject_cast<const QStackedWidget*>(a->parentWidget());
        if (!pages && !a->isVisible()) continue;
        const QWidget* rows = a->widget();
        const int need = std::max(rows->minimumSizeHint().width(), rows->minimumWidth());
        const int bar = a->verticalScrollBar()->sizeHint().width() + std::max(0, a->style()->pixelMetric(QStyle::PM_ScrollView_ScrollBarSpacing, nullptr, a));
        most = std::max(most, a->isVisible() ? need - a->viewport()->width() : need + 2 * a->frameWidth() + bar - pages->width());
    }
    return most;
}

bool scrolled(const QDialog* d) { return d->property(kScrolled).toBool(); }

}  // namespace montage::dialogfit
