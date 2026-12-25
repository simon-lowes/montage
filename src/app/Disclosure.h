// Montage — a group of a dialog's rows that opens and closes: a heading to press (or Space on the keyboard), a line
// beside it that says what is set inside while it is closed, and the rows.
#pragma once

#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QResizeEvent>
#include <QToolButton>
#include <QVBoxLayout>
#include <functional>

namespace montage {

// One line of text that ends in … where it has no room; the whole of it is its tooltip then.
class ElidedLabel : public QLabel {
public:
    using QLabel::QLabel;
    void setWhole(const QString& text) {
        whole_ = text;
        elide();
        updateGeometry();
    }
    const QString& whole() const { return whole_; }
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(whole_) + 2, fontMetrics().height()}; }
    QSize minimumSizeHint() const override { return {0, fontMetrics().height()}; }

protected:
    void resizeEvent(QResizeEvent* e) override {
        QLabel::resizeEvent(e);
        elide();
    }

private:
    void elide() {
        const QString shown = fontMetrics().elidedText(whole_, Qt::ElideRight, width());
        setText(shown);
        setToolTip(shown == whole_ ? QString() : whole_);
    }
    QString whole_;
};

class Disclosure : public QWidget {
public:
    Disclosure(const QString& title, const QString& name, QWidget* parent) : QWidget(parent) {
        setObjectName(name);
        heading_ = new QToolButton(this);
        heading_->setObjectName(name + QStringLiteral("Heading"));
        heading_->setText(title);
        heading_->setCheckable(true);
        heading_->setAutoRaise(true);
        heading_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        heading_->setFocusPolicy(Qt::StrongFocus);
        QFont bold = heading_->font();
        bold.setBold(true);
        heading_->setFont(bold);
        note_ = new ElidedLabel(this);
        note_->setTextFormat(Qt::PlainText);
        note_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        rows_ = new QWidget(this);
        form_ = new QFormLayout(rows_);
        form_->setContentsMargins(22, 2, 0, 8);
        form_->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
        auto* top = new QHBoxLayout;
        top->setContentsMargins(0, 0, 0, 0);
        top->addWidget(heading_);
        top->addWidget(note_, 1);
        auto* all = new QVBoxLayout(this);
        all->setContentsMargins(0, 0, 0, 0);
        all->setSpacing(0);
        all->addLayout(top);
        all->addWidget(rows_);
        connect(heading_, &QToolButton::toggled, this, [this](bool on) {
            show(on);
            if (toggled) toggled(on);
        });
        show(false);
    }

    QFormLayout* form() const { return form_; }
    QWidget* rows() const { return rows_; }
    QToolButton* heading() const { return heading_; }
    bool isOpen() const { return heading_->isChecked(); }
    void setOpen(bool on) { heading_->setChecked(on); }
    // What is set inside, for whoever does not open it (also what a screen reader says of the heading).
    void setNote(const QString& text) {
        if (note_->whole() == text) return;
        note_->setWhole(text);
        heading_->setAccessibleDescription(text);
    }
    QString note() const { return note_->whole(); }
    void setNotePalette(const QPalette& p) { note_->setPalette(p); }

    std::function<void(bool)> toggled;

private:
    void show(bool on) {
        rows_->setVisible(on);
        note_->setVisible(!on);
        heading_->setArrowType(on ? Qt::DownArrow : isRightToLeft() ? Qt::LeftArrow : Qt::RightArrow);
    }

    QToolButton* heading_ = nullptr;
    ElidedLabel* note_ = nullptr;
    QWidget* rows_ = nullptr;
    QFormLayout* form_ = nullptr;
};

}  // namespace montage
