// Montage — what a window's start puts off until the window can be seen: done once it has been drawn for the first time.
#pragma once

#include <QEvent>
#include <QObject>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <utility>

namespace montage {

// `then`, once `window` has been drawn for the first time and everything asked for as it was shown has been done. Never
// for a window that is never drawn, or closed first. (Those asked for last are done first.)
class AfterPaint : public QObject {
public:
    AfterPaint(QWidget* window, std::function<void()> then) : QObject(window), then_(std::move(then)) { window->installEventFilter(this); }
    bool eventFilter(QObject* window, QEvent* e) override {
        if (e->type() == QEvent::Paint) {
            window->removeEventFilter(this);
            // (a timer of no time: the drawing goes on after this)
            QTimer::singleShot(0, this, [this] {
                deleteLater();
                std::exchange(then_, nullptr)();
            });
        }
        return false;
    }

private:
    std::function<void()> then_;
};

}  // namespace montage
