// Montage tests — every dialog the application can open, opened. Each is known by a name: its class, or for one built
// where it is used (a plain QDialog) its object name. `dialogsInSource` reads the names out of src/app, so a dialog
// written later that no test opens is found; DialogWatch looks at each dialog as it is shown: how much room it needs,
// how large it opened, and whether its buttons are in sight, and closes it again (or does something else with it).
#pragma once

#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <functional>
#include <map>

#include "DialogFit.h"

namespace montage::testing {

// A dialog's name: its class ("ExportDialog"), or a plain QDialog's object name ("speedDurationDialog").
inline QString dialogName(const QDialog* d) {
    const QString type = QString::fromLatin1(d->metaObject()->className()).section(QStringLiteral("::"), -1);
    if (type != QLatin1String("QDialog")) return type == QLatin1String("Dialog") ? QStringLiteral("KeymapDialog") : type;
    return d->objectName().isEmpty() ? QStringLiteral("(a QDialog without a name, “%1”)").arg(d->windowTitle()) : d->objectName();
}

// The dialogs the application's source makes, by the same names, each with where it is. A plain QDialog whose name is
// not set within three lines of its making is listed as such.
inline std::map<QString, QString> dialogsInSource(const QString& folder) {
    std::map<QString, QString> out;
    static const QRegularExpression type(QStringLiteral(R"(^\s*class\s+(\w+)\s*(?:final\s*)?:\s*public\s+(QDialog|QWizard)\b)"));
    static const QRegularExpression plain(QStringLiteral(R"(\bQDialog\s+\w+\s*[({]|\bnew\s+QDialog\s*[({]|<QDialog>\s*\()"));
    static const QRegularExpression name(QStringLiteral(R"re(setObjectName\(\s*(?:QStringLiteral\(|QLatin1String\()?"(\w+)")re"));
    for (const QString& file : QDir(folder).entryList({QStringLiteral("*.h"), QStringLiteral("*.cpp")}, QDir::Files)) {
        QFile f(QDir(folder).filePath(file));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            const QString line = lines[i].section(QStringLiteral("//"), 0, 0);
            const QString where = QStringLiteral("%1:%2").arg(file).arg(i + 1);
            if (const auto m = type.match(line); m.hasMatch())
                out[m.captured(1) == QLatin1String("Dialog") ? QStringLiteral("KeymapDialog") : m.captured(1)] = where;
            if (!plain.match(line).hasMatch()) continue;
            QString called;
            for (int k = i; k < std::min(int(lines.size()), i + 4) && called.isEmpty(); ++k)
                if (const auto m = name.match(lines[k]); m.hasMatch()) called = m.captured(1);
            out[called.isEmpty() ? QStringLiteral("(a QDialog without a name at %1)").arg(where) : called] = where;
        }
    }
    return out;
}

// What was seen of one dialog.
struct DialogSeen {
    QString name;
    QString openedBy;
    QSize needs;    // the least size it could be shown at before it was made to fit
    QSize shown;    // as it opened
    bool scrolled = false;
    QStringList problems;
};

class DialogWatch : public QObject {
public:
    explicit DialogWatch(const QSize& room) : room_(room) {
        dialogfit::setRoom(room);
        qApp->installEventFilter(this);  // (after the application's own, so it sees a dialog before that has fitted it)
        // A menu that opens: an item of it chosen (`choose` says which), or closed, so a test never waits in one.
        QObject::connect(&menus_, &QTimer::timeout, this, [this] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            QAction* item = choose ? choose(menu) : nullptr;
            if (!item) return void(menu->close());
            menu->setActiveAction(item);
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(menu, &enter);
        });
        menus_.start(25);
    }
    ~DialogWatch() override {
        qApp->removeEventFilter(this);
        dialogfit::setRoom({});
    }

    std::map<QString, DialogSeen> seen;
    QStringList asked;  // questions and messages, which Qt lays out: what each said
    QString openedBy;
    size_t count = 0;   // how many dialogs, questions and messages apart
    // Instead of closing each dialog once it has been looked at (given its name).
    std::function<void(QDialog*, const QString&)> then;
    // The item to choose in a menu that opens (none: it is closed).
    std::function<QAction*(QMenu*)> choose;
    // Given each dialog as it is looked at, before it is closed (pictures of them).
    std::function<void(QDialog*, const DialogSeen&)> look;

    // Runs `open` and waits until every dialog it opened has been looked at and closed.
    void open(const QString& by, const std::function<void()>& open) {
        openedBy = by;
        open_.clear();
        open();
        finish();
    }
    // Waits until every dialog that is open and not yet looked at has been.
    void finish() {
        QElapsedTimer t;
        t.start();
        do {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        } while (pending() && t.elapsed() < 20000);
    }

protected:
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() != QEvent::Show || e->spontaneous()) return false;
        auto* d = qobject_cast<QDialog*>(o);
        if (!d || !d->isWindow() || open_.contains(d)) return false;
        open_ << d;
        const QSize needs = d->layout() ? dialogfit::leastSize(d) : d->minimumSize();
        QTimer::singleShot(30, d, [this, d, needs] {
            lookAt(d, needs);
            open_.removeAll(d);
            const QString name = dialogName(d);
            if (then) then(d, name);
            else shut(d);
        });
        return false;
    }

public:
    static void shut(QDialog* d) {
        const QPointer<QDialog> p = d;
        d->reject();
        if (p && p->isVisible()) p->close();
        if (p && p->isVisible()) p->done(0);
    }

private:
    bool pending() {
        open_.removeAll(QPointer<QDialog>());
        return !open_.isEmpty();
    }

    void lookAt(QDialog* d, const QSize& needs) {
        DialogSeen s;
        if (!d->inherits("QMessageBox")) ++count;
        s.name = dialogName(d), s.openedBy = openedBy, s.needs = needs, s.shown = d->size(), s.scrolled = dialogfit::scrolled(d);
        if (auto* m = qobject_cast<QMessageBox*>(d)) asked << QStringLiteral("%1: %2").arg(openedBy, m->text());
        if (d->width() > room_.width() || d->height() > room_.height())
            s.problems << QStringLiteral("is %1 × %2, more than %3 × %4").arg(d->width()).arg(d->height()).arg(room_.width()).arg(room_.height());
        // Its buttons: all of each in sight, not in what scrolls.
        for (QPushButton* b : d->findChildren<QPushButton*>()) {
            if (b->window() != d || !b->isVisible()) continue;
            const bool boxed = qobject_cast<QDialogButtonBox*>(b->parentWidget());
            bool scrolls = false;
            for (QWidget* p = b->parentWidget(); p && p != d; p = p->parentWidget()) scrolls = scrolls || qobject_cast<QAbstractScrollArea*>(p);
            if (!boxed && (scrolls || !b->isDefault())) continue;
            const QRect in(b->mapTo(d, QPoint(0, 0)), b->size());
            if (scrolls || !d->rect().contains(in)) s.problems << QStringLiteral("button “%1” out of sight").arg(b->text());
        }
        // Its rows are not wider than what shows them (on its other pages too), and every text has the room it needs.
        if (const int cut = dialogfit::rowsCutBy(d); cut > 0) s.problems << QStringLiteral("rows %1 wider than what shows them").arg(cut);
        for (QWidget* w : d->findChildren<QWidget*>()) {
            if (w->window() != d || !w->isVisible() || d->inherits("QMessageBox")) continue;  // (Qt lays a message out)
            const auto* label = qobject_cast<QLabel*>(w);
            const bool text = (label && !label->text().isEmpty()) || qobject_cast<QCheckBox*>(w) || qobject_cast<QRadioButton*>(w) || qobject_cast<QPushButton*>(w);
            if (!text) continue;
            const QString said = label ? label->text() : static_cast<QAbstractButton*>(w)->text();
            // (UTF-8 taken for Latin-1 on its way there)
            if (said.contains(QChar(0xC3)) && QString::fromUtf8(said.toLatin1()) != said && !QString::fromUtf8(said.toLatin1()).contains(QChar::ReplacementCharacter))
                s.problems << QStringLiteral("“%1” has letters read wrong").arg(said.left(50));
            QSize least = w->minimumSizeHint().boundedTo(w->maximumSize());
            // (a path or a note cut short on purpose has the whole of it in its tooltip)
            if (w->sizePolicy().horizontalPolicy() == QSizePolicy::Ignored && (w->toolTip().contains(said) || said.endsWith(QChar(0x2026)))) least.setWidth(0);
            const int tall = label && label->wordWrap() ? std::min(label->heightForWidth(label->width()), label->maximumHeight()) : least.height();
            if (w->width() < least.width() || w->height() < tall)
                s.problems << QStringLiteral("“%1” has %2 × %3 of the %4 × %5 it needs").arg(said.left(50)).arg(w->width()).arg(w->height()).arg(least.width()).arg(tall);
        }
        auto it = seen.find(s.name);
        if (it == seen.end() || it->second.needs.height() < s.needs.height() || !s.problems.isEmpty()) {
            if (it != seen.end()) s.problems = it->second.problems + s.problems;
            seen[s.name] = s;
        }
        if (look) look(d, s);
    }

    QSize room_;
    QTimer menus_;
    QList<QPointer<QDialog>> open_;
};

}  // namespace montage::testing
