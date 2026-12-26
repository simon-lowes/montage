#include "MetersPanel.h"

#include <QEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <algorithm>

#include "AudioAnalysisWidget.h"
#include "AudioMeterWidget.h"
#include "LoudnessReadout.h"

namespace montage {

namespace {
constexpr int kBarsWanted = 120;  // the meters' height before what is beneath them has to scroll
constexpr int kGap = 2;
}  // namespace

MetersPanel::MetersPanel(AudioMeterWidget* bars, LoudnessReadout* loudness, AudioAnalysisWidget* analysis, QWidget* parent)
    : QWidget(parent), bars_(bars), loudness_(loudness) {
    bars_->setParent(this);
    readouts_ = new QWidget;
    auto* v = new QVBoxLayout(readouts_);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(kGap);
    v->addWidget(loudness);
    v->addWidget(analysis, 1);
    scroll_ = new QScrollArea(this);
    scroll_->setObjectName(QStringLiteral("meterReadouts"));
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setFocusPolicy(Qt::NoFocus);  // (its controls take the keyboard, and it follows them)
    scroll_->setWidget(readouts_);
}

QSize MetersPanel::sizeHint() const {
    const QSize r = readouts_->sizeHint();
    return {std::max(bars_->sizeHint().width(), r.width()), bars_->sizeHint().height() + kGap + r.height()};
}

QSize MetersPanel::minimumSizeHint() const {
    const int w = readouts_->minimumSizeHint().width() + scroll_->verticalScrollBar()->sizeHint().width();
    return {std::max(bars_->minimumSizeHint().width(), w), bars_->minimumSizeHint().height() + kGap + 60};
}

void MetersPanel::arrange() {
    const int beneath = readouts_->minimumSizeHint().height();
    // With room for everything the meters and the analysis share what the loudness leaves; short of it, the meters keep
    // their height and the rest scrolls.
    const int shared = (height() - loudness_->sizeHint().height() - 2 * kGap) / 2;
    int bars = height() - kGap - beneath >= kBarsWanted ? std::max(kBarsWanted, shared) : std::min(kBarsWanted, (height() - kGap) / 2);
    bars = std::max(bars, bars_->minimumSizeHint().height());
    bars_->setGeometry(0, 0, width(), bars);
    scroll_->setGeometry(0, bars + kGap, width(), std::max(0, height() - bars - kGap));
}

bool MetersPanel::event(QEvent* e) {
    if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) {
        updateGeometry();
        arrange();
    }
    return QWidget::event(e);
}

void MetersPanel::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    arrange();
}

}  // namespace montage
