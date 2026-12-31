#include "MonitorPanel.h"

#include "Accessibility.h"
#include "OverflowBar.h"
#include "Settings.h"

#include "ExposureView.h"

#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QDrag>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QResizeEvent>
#include <QSettings>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

#include <QFutureWatcher>
#include <QThreadPool>
#include <QtConcurrent>

#include "DisplayCalibration.h"
#include "EditorState.h"
#include "HdrSurface.h"
#include "PlaybackController.h"
#include "media/Capture.h"
#include "media/Image.h"
#include "media/MediaPool.h"
#include "render/ColorSpace.h"
#include "render/Compositor.h"
#include "render/HdrView.h"
#include "render/MonitorCalibration.h"
#include "render/Spherical.h"
#include "core/EditOps.h"
#include "Theme.h"

namespace montage {

// ---------------------------------------------------------------------------
// ViewerWidget

ViewerWidget::ViewerWidget(QWidget* parent) : QWidget(parent) {
    setMinimumSize(160, 90);
    setAttribute(Qt::WA_OpaquePaintEvent);
    connect(&DisplayCalibration::instance(), &DisplayCalibration::changed, this, qOverload<>(&QWidget::update));
}

QImage ViewerWidget::drawnImage() {
    if (image_.isNull()) return {};
    return calibrated_[0].get(overlaid() ? shownImage() : image_, DisplayCalibration::instance().screenLut(screen()));
}

void ViewerWidget::setImage(const QImage& img, FrameTime t) {
    const bool reshaped = img.isNull() != image_.isNull() || img.size() != image_.size();
    image_ = img;
    imageTime_ = t;
    // Under the HDR surface the SDR picture is not seen: repainted (and the drawing over it sent again) only when its
    // place moved, or when the exposure check, drawn from it, is on.
    if (!hdrShowing() || reshaped || overlaid()) update();
    // Overlays that move with playback (ADR streamers, handles on animated clips) repaint with each picture: theirs are
    // sent along with it, when they changed.
    else if (!overlays_.empty()) refreshOverlay(false);
    if (surface_ && reshaped) updateHdr();  // (the picture's place moved)
}

void ViewerWidget::setPlaceholder(const QString& text) {
    placeholder_ = text;
    update();
}

void ViewerWidget::setSafeMargins(bool on) {
    safe_ = on;
    update();
}

void ViewerWidget::setExposureView(int mode) {
    exposure_ = std::clamp(mode, 0, int(ExposureView::OutOfGamutP3));
    update();
}

void ViewerWidget::setFocusPeaking(bool on) {
    peaking_ = on;
    if (!on) {
        // (turned on again later, no old frame's peaking is shown while the new one is worked out)
        peaked_ = QImage();
        peakedKey_ = -1;
        ++peakingTurn_;  // (and what is being peaked now is not kept when it lands)
    }
    update();
}

void ViewerWidget::setPeakingColour(const QColor& colour) {
    peakingColour_ = colour;
    update();
}

void ViewerWidget::setPeakingSensitivity(int sensitivity) {
    peakingSensitivity_ = std::clamp(sensitivity, 0, 2);
    update();
}

void ViewerWidget::setPeakingAtMonitorSize(bool on) {
    peakingAtMonitorSize_ = on;
    update();
}

QSize ViewerWidget::peakingSize() const {
    if (!peakingAtMonitorSize_) return image_.size();
    // The picture's area in device pixels, as it reaches the screen (zoomed in, no more than the picture's own).
    QSizeF r = imageRect().size() * devicePixelRatioF();
    if (zoom_ > 1) r = r.boundedTo((r / zoom_).expandedTo(QSizeF(image_.size())));
    return QSize(std::max(1, int(std::lround(r.width()))), std::max(1, int(std::lround(r.height()))));
}

void ViewerWidget::setSignal(const QImage& signal, FrameTime t, const QString& space) {
    signal_ = signal;
    signalTime_ = t;
    signalSpace_ = space;
    if (exposure_ >= int(ExposureView::OutOfGamut709)) update();
}

namespace {
std::mutex peakingGateMutex;
std::function<void()> peakingGate;

// The picture peaked: found in `image` at `size` (scaled as the monitor draws it), painted over `over` (an exposure check's
// view of it) when there is one.
QImage peakedAt(const QImage& image, const QImage& over, QSize size, const QColor& colour, int sensitivity) {
    auto at = [&](const QImage& img) { return size == img.size() ? img : img.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation); };
    return focusPeakingView(at(image), colour, sensitivity, over.isNull() ? QImage() : at(over));
}
}  // namespace

void ViewerWidget::setPeakingGateForTesting(std::function<void()> gate) {
    std::lock_guard lock(peakingGateMutex);
    peakingGate = std::move(gate);
}

QString ViewerWidget::peakingWanted(QImage& exposed, QSize& size) const {
    exposed = exposure_ ? exposedImage() : image_;
    // Peaking is found in the picture itself (not in an exposure check's stripes and bands), at the monitor's size (scaled
    // as it is drawn) or in its own pixels.
    size = peakingSize();
    return QStringLiteral("%1 %2 %3 %4x%5").arg(peakingColour_.name()).arg(peakingSensitivity_).arg(exposure_)
        .arg(size.width()).arg(size.height());
}

QImage ViewerWidget::shownImage() const {
    if (!overlaid() || image_.isNull()) return image_;
    QImage exposed;
    QSize size;
    const QString state = peakingWanted(exposed, size);
    if (!peaking_) return exposed;
    if (peakedKey_ != exposed.cacheKey() || peakedState_ != state || peaked_.isNull()) {
        peaked_ = peakedAt(image_, exposure_ ? exposed : QImage(), size, peakingColour_, peakingSensitivity_);
        peakedKey_ = exposed.cacheKey();
        peakedState_ = state;
    }
    return peaked_;
}

QImage ViewerWidget::paintedPicture() {
    if (!overlaid() || image_.isNull()) return image_;
    QImage exposed;
    QSize size;
    const QString state = peakingWanted(exposed, size);
    if (!peaking_) return exposed;
    if (peakedKey_ == exposed.cacheKey() && peakedState_ == state && !peaked_.isNull()) return peaked_;
    if (!peakingWatch_) {
        // Worked out off the interface thread; one at a time, so frames that came meanwhile are passed over for the latest.
        peakingWatch_ = new QFutureWatcher<QImage>(this);
        const qint64 key = exposed.cacheKey();
        connect(peakingWatch_, &QFutureWatcher<QImage>::finished, this, [this, key, state, turn = peakingTurn_] {
            const QImage result = peakingWatch_->result();
            peakingWatch_->deleteLater();
            peakingWatch_ = nullptr;
            // Kept unless peaking went off meanwhile, or the picture as it is now was peaked on the spot (shownImage).
            QImage exposedNow;
            QSize sizeNow;
            const QString stateNow = peakingWanted(exposedNow, sizeNow);
            if (peaking_ && turn == peakingTurn_ && !(peakedKey_ == exposedNow.cacheKey() && peakedState_ == stateNow && !peaked_.isNull())) {
                peaked_ = result;
                peakedKey_ = key;
                peakedState_ = state;
            }
            update();  // (and if this was not the latest picture asked for, that one is peaked next)
            emit peakingShown();
        });
        peakingWatch_->setFuture(QtConcurrent::run([image = image_, over = exposure_ ? exposed : QImage(), size,
                                                    colour = peakingColour_, sensitivity = peakingSensitivity_] {
            std::function<void()> gate;
            {
                std::lock_guard lock(peakingGateMutex);
                gate = peakingGate;
            }
            if (gate) gate();
            return peakedAt(image, over, size, colour, sensitivity);
        }));
    }
    // Meanwhile the last picture peaked, or the first time the picture without peaking.
    return peaked_.isNull() ? exposed : peaked_;
}

QImage ViewerWidget::exposedImage() const {
    const bool gamut = exposure_ >= int(ExposureView::OutOfGamut709);
    // The gamut checks need the frame as delivered: none marked while the one at hand is another frame's.
    const QImage signal = gamut && !signal_.isNull() && signalTime_ == imageTime_ ? signal_ : QImage();
    if (exposedKey_ != image_.cacheKey() || exposedMode_ != exposure_ || exposedSignalKey_ != (signal.isNull() ? -1 : signal.cacheKey())) {
        exposed_ = !gamut ? montage::exposureView(image_, ExposureView(exposure_))
                          : montage::gamutView(image_, signal, signalSpace_,
                                               exposure_ == int(ExposureView::OutOfGamutP3) ? Primaries::P3D65 : Primaries::Bt709);
        exposedKey_ = image_.cacheKey();
        exposedSignalKey_ = signal.isNull() ? -1 : signal.cacheKey();
        exposedMode_ = exposure_;
    }
    return exposed_;
}

QRectF ViewerWidget::twoUpRect(bool right) const {
    // Each half fitted to the picture's shape (the sequence's, from whichever image there is).
    const double gap = 6, labelH = fontMetrics().height() + 8;
    const QRectF half(right ? width() / 2.0 + gap / 2 : 0, 0, width() / 2.0 - gap / 2, std::max(1.0, height() - labelH));
    QSize shape = twoUpImages_[0].isNull() ? twoUpImages_[1].size() : twoUpImages_[0].size();
    if (shape.isEmpty()) shape = image_.isNull() ? QSize(16, 9) : image_.size();
    const QSizeF fs = QSizeF(shape).scaled(half.size(), Qt::KeepAspectRatio);
    return QRectF(half.center().x() - fs.width() / 2, half.center().y() - fs.height() / 2, fs.width(), fs.height());
}

void ViewerWidget::setTwoUp(const QImage& left, const QImage& right, const QString& leftLabel, const QString& rightLabel) {
    twoUp_ = true;
    twoUpImages_[0] = left, twoUpImages_[1] = right;
    twoUpLabels_[0] = leftLabel, twoUpLabels_[1] = rightLabel;
    update();
    if (surface_) updateHdr();
}

void ViewerWidget::clearTwoUp() {
    twoUp_ = false;
    twoUpImages_[0] = twoUpImages_[1] = QImage();
    update();
    if (surface_) updateHdr();
}

void ViewerWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    paintContent(p, true);
#ifdef MONTAGE_HDR_VIEWER
    // Under the HDR surface, what changed goes to it too (straight away, not at the next look).
    if (hdrShowing()) refreshOverlay(true);
#endif
}

void ViewerWidget::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (QWindow* top = window()->windowHandle(); top && top != calibrationWindow_) {
        // Moved to another screen: drawn through that screen's calibration (paused too).
        disconnect(calibrationWatch_);
        calibrationWindow_ = top;
        calibrationWatch_ = connect(top, &QWindow::screenChanged, this, [this] {
            update();
            emit displayMoved();
        });
    }
    updateHdr();  // (nothing was sent while hidden)
}

void ViewerWidget::paintContent(QPainter& p, bool picture) {
    p.fillRect(rect(), QColor(0x0e, 0x0f, 0x11));
    // The pictures through this display's calibration, last (render/MonitorCalibration.h).
    const std::shared_ptr<const Lut3D> lut = DisplayCalibration::instance().screenLut(screen());
    if (twoUp_) {
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        for (int i = 0; i < 2; ++i) {
            const QRectF r = twoUpRect(i == 1);
            if (twoUpImages_[i].isNull()) p.fillRect(r, Qt::black);
            else p.drawImage(r, calibrated_[2 + i].get(twoUpImages_[i], lut));
            p.setPen(QPen(QColor(255, 255, 255, 60), 1));
            p.drawRect(r.adjusted(-0.5, -0.5, 0.5, 0.5));
            p.setPen(QColor(235, 235, 235));
            p.drawText(QRectF(r.left(), r.bottom() + 2, r.width(), fontMetrics().height() + 4), Qt::AlignCenter, twoUpLabels_[i]);
        }
        return;
    }
    if (image_.isNull()) {
        p.setPen(theme::kTextDim);
        p.drawText(rect(), Qt::AlignCenter, placeholder_);
        return;
    }
    const QRectF r = imageRect();
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (picture || overlaid()) {
        // (the exposure check and focus peaking are an SDR picture, drawn over HDR too)
        painted_ = overlaid() ? paintedPicture() : image_;
        p.drawImage(r, calibrated_[0].get(painted_, lut));
    } else {
        // Where the HDR surface's picture shows through.
        p.save();
        p.setCompositionMode(QPainter::CompositionMode_Clear);
        p.fillRect(r, Qt::transparent);
        p.restore();
    }
    if (safe_) {
        p.setPen(QPen(QColor(255, 255, 255, 90), 1, Qt::DashLine));
        p.drawRect(r.adjusted(r.width() * 0.05, r.height() * 0.05, -r.width() * 0.05, -r.height() * 0.05));
        p.drawRect(r.adjusted(r.width() * 0.1, r.height() * 0.1, -r.width() * 0.1, -r.height() * 0.1));
        p.drawLine(QPointF(r.center().x() - 10, r.center().y()), QPointF(r.center().x() + 10, r.center().y()));
        p.drawLine(QPointF(r.center().x(), r.center().y() - 10), QPointF(r.center().x(), r.center().y() + 10));
    }
    if (!compare_.isNull()) {
        // The reference fitted to the same area, shown left of the divider.
        const QSizeF fs = QSizeF(compare_.size()).scaled(r.size(), Qt::KeepAspectRatio);
        const QRectF rr(r.center().x() - fs.width() / 2, r.center().y() - fs.height() / 2, fs.width(), fs.height());
        const double x = dividerX();
        p.save();
        p.setClipRect(QRectF(r.left(), r.top(), x - r.left(), r.height()));
        p.fillRect(r, QColor(0x0e, 0x0f, 0x11));
        p.drawImage(rr, calibrated_[1].get(compare_, lut));
        p.restore();
        p.setPen(QPen(QColor(255, 255, 255, 200), 1));
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.setBrush(QColor(255, 255, 255, 220));
        p.drawEllipse(QPointF(x, r.center().y()), 4, 4);
        QFont f = p.font();
        f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1));
        p.setFont(f);
        const QFontMetrics fm(f);
        auto tag = [&](const QString& text, bool left) {
            const QSizeF ts(fm.horizontalAdvance(text) + 10, fm.height() + 4);
            const QRectF box(left ? r.left() + 6 : r.right() - 6 - ts.width(), r.top() + 6, ts.width(), ts.height());
            p.fillRect(box, QColor(0, 0, 0, 150));
            p.setPen(QColor(235, 235, 235));
            p.drawText(box, Qt::AlignCenter, text);
        };
        tag(compareLabel_.isEmpty() ? tr("Reference") : compareLabel_, true);
        tag(tr("Current"), false);
    }
    for (const auto& paint : overlays_) paint(p, r);
}

void ViewerWidget::setCompare(const QImage& reference, const QString& label) {
    compare_ = reference;
    compareLabel_ = label;
    update();
}

void ViewerWidget::clearCompare() {
    compare_ = QImage();
    draggingSplit_ = false;
    update();
}

void ViewerWidget::setSplit(double s) {
    split_ = std::clamp(s, 0.0, 1.0);
    update();
}

double ViewerWidget::dividerX() const {
    const QRectF r = imageRect();
    return r.left() + r.width() * split_;
}

void MonitorPanel::setFiguresShown(bool on) {
    figures_ = on;
    viewer_->update();
}

QString MonitorPanel::figuresText() const {
    const PlaybackFigures f = controller_->figures();
    const Sequence* s = controller_->sequence();
    if (!s || (f.due == 0 && !controller_->isPlaying())) return tr("Playback figures: press play");
    const QString scale = f.scale >= 1 ? tr("Full") : QStringLiteral("1/%1").arg(std::lround(1 / f.scale));
    QStringList lines{tr("%1 of %2 frames a second, resolution %3").arg(f.shownPerSecond, 0, 'f', 1).arg(QString::number(s->fpsValue(), 'g', 4), scale)};
    if (f.due > 0) lines << tr("%1 of %2 frames late, %3 not shown").arg(f.late).arg(f.due).arg(f.skipped);  // (counted at normal speed)
    if (f.drawing > 0) lines << tr("%1 ms to draw a frame").arg(f.drawing, 0, 'f', 1);
    if (f.firstPicture >= 0) lines << tr("%1 ms from play to the first picture").arg(std::lround(f.firstPicture));
    return lines.join(QLatin1Char('\n'));
}

int ViewerWidget::shownWidth() const { return isVisible() ? int(std::lround(imageRect().width() * devicePixelRatioF())) : 0; }

QRectF ViewerWidget::imageRect() const {
    if (image_.isNull()) return {};
    const QSizeF s = QSizeF(image_.size()).scaled(size(), Qt::KeepAspectRatio) * zoom_;
    return QRectF((width() - s.width()) / 2 + pan_.x(), (height() - s.height()) / 2 + pan_.y(), s.width(), s.height());
}

void ViewerWidget::zoomAt(const QPointF& at, double factor) {
    if (!(factor > 0) || !std::isfinite(factor)) return;
    const QRectF before = imageRect();
    const double was = zoom_;
    zoom_ = std::clamp(zoom_ * factor, 0.1, 32.0);
    if (before.isEmpty()) return viewMoved();
    // The picture's point under `at` stays under it.
    const double k = zoom_ / was;
    const QPointF centre(width() / 2.0, height() / 2.0);
    const QPointF oldMid = before.center();
    pan_ = at + (oldMid - at) * k - centre;
    viewMoved();
}

void ViewerWidget::panBy(const QPointF& delta) {
    pan_ += delta;
    viewMoved();
}

void ViewerWidget::fitView() {
    zoom_ = 1;
    pan_ = {};
    viewMoved();
}

void ViewerWidget::viewMoved() {
    // At least a little of the picture stays on the monitor.
    if (!image_.isNull()) {
        const QSizeF s = QSizeF(image_.size()).scaled(size(), Qt::KeepAspectRatio) * zoom_;
        const double keep = 32;
        const double mx = std::max(0.0, (width() + s.width()) / 2 - keep), my = std::max(0.0, (height() + s.height()) / 2 - keep);
        pan_ = QPointF(std::clamp(pan_.x(), -mx, mx), std::clamp(pan_.y(), -my, my));
    }
#ifdef MONTAGE_HDR_VIEWER
    if (surface_ && hdrPicture_) surface_->setPicture(hdrPicture_, imageRect());
#endif
    update();
}

bool ViewerWidget::event(QEvent* e) {
    if (e->type() == QEvent::NativeGesture) {
        auto* g = static_cast<QNativeGestureEvent*>(e);
        switch (g->gestureType()) {
            case Qt::ZoomNativeGesture:  // value: the change in scale (0.1 is 10 % bigger)
                if (!twoUp_) zoomAt(g->position(), std::clamp(1 + g->value(), 0.05, 20.0));
                break;
            case Qt::SmartZoomNativeGesture:
                fitView();
                break;
            case Qt::PanNativeGesture:
                if (!twoUp_) panBy(g->delta());
                break;
            case Qt::SwipeNativeGesture:
                // A swipe with no distance gives its direction (degrees, 0 right and 90 up): a quarter of the monitor.
                if (twoUp_) break;
                if (!g->delta().isNull()) panBy(g->delta());
                else {
                    const double a = g->value() * M_PI / 180;
                    panBy(QPointF(std::cos(a) * width() / 4, -std::sin(a) * height() / 4));
                }
                break;
            default:
                break;
        }
        e->accept();
        return true;
    }
    return QWidget::event(e);
}

void ViewerWidget::setLookAround(bool on) {
    if (lookAround_ == on) return;
    lookAround_ = on;
    if (on) setCursor(Qt::OpenHandCursor);
    else unsetCursor();
}

void ViewerWidget::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    if (container_) container_->setGeometry(rect());
#ifdef MONTAGE_HDR_VIEWER
    if (surface_ && hdrPicture_) surface_->setPicture(hdrPicture_, imageRect());
#endif
}

void ViewerWidget::setHdrViewer(bool on) {
    if (hdrWanted_ == on) return;
    hdrWanted_ = on;
    hdrStatus_.clear();  // asked again: try the display again
    if (!on) {
        dropHdrSurface();
        hdrPicture_.reset();  // (stale by the time it is turned on again)
    }
    updateHdr();
}

void ViewerWidget::setHdrPicture(HdrPicturePtr picture) {
    hdrPicture_ = std::move(picture);
    updateHdr();
}

HdrSurface* ViewerWidget::hdrSurface() const { return surface_; }

bool ViewerWidget::hdrShowing() const {
#ifdef MONTAGE_HDR_VIEWER
    return surface_ && container_ && container_->isVisible() && surface_->hdrActive();
#else
    return false;
#endif
}

QString hdrShownAsText(bool wanted, bool showing, Transfer described, Transfer picture, const QString& why) {
    if (!wanted) return {};
    if (showing) {
        if (described == Transfer::Hlg) return ViewerWidget::tr("HLG");
        if (described == Transfer::Pq)
            return picture == Transfer::Hlg ? ViewerWidget::tr("PQ (converted from HLG)") : ViewerWidget::tr("PQ");
        return ViewerWidget::tr("HDR");
    }
    // (an SDR picture: no reason; the display's own refusal said as the menu says it; any other reason as it is)
    if (why.isEmpty()) return ViewerWidget::tr("SDR");
    if (why == ViewerWidget::tr("This display does not show HDR")) return ViewerWidget::tr("SDR: this display does not take HDR");
    return ViewerWidget::tr("SDR: %1").arg(why.left(1).toLower() + why.mid(1));
}

QString ViewerWidget::hdrShownAs() const {
    Transfer described = Transfer::Linear;
#ifdef MONTAGE_HDR_VIEWER
    if (surface_) described = surface_->describedTransfer();
#endif
    return hdrShownAsText(hdrWanted_, hdrShowing(), described, hdrPicture_ ? hdrPicture_->transfer : Transfer::Pq, hdrStatus_);
}

double ViewerWidget::hdrSdrWhiteNits() const {
#ifdef MONTAGE_HDR_VIEWER
    if (surface_ && surface_->sdrWhiteNits() > 0) return surface_->sdrWhiteNits();
#endif
    return 203;
}

double ViewerWidget::hdrHeadroom() const {
#ifdef MONTAGE_HDR_VIEWER
    if (hdrShowing()) return surface_->headroom();
#endif
    return 1;
}

QImage ViewerWidget::overlayImage() {
    const qreal dpr = devicePixelRatioF();
    QImage img(QSize(std::max(1, qRound(width() * dpr)), std::max(1, qRound(height() * dpr))), QImage::Format_ARGB32_Premultiplied);
    img.setDevicePixelRatio(dpr);
    img.fill(Qt::transparent);
    QPainter p(&img);
    paintContent(p, false);
    return img;
}

void ViewerWidget::refreshOverlay(bool changed) {
#ifdef MONTAGE_HDR_VIEWER
    if (!hdrShowing()) return;
    QImage img = overlayImage();
    if (!changed && img == lastOverlay_) return;  // (unchanged: nothing to upload)
    lastOverlay_ = img;
    surface_->setOverlay(img);
#else
    Q_UNUSED(changed);
#endif
}

void ViewerWidget::dropHdrSurface() {
#ifdef MONTAGE_HDR_VIEWER
    if (overlayTimer_) overlayTimer_->stop();
    surface_ = nullptr;
    if (container_) container_->deleteLater();  // (the surface with it)
    container_ = nullptr;
    lastOverlay_ = QImage();
#endif
}

void ViewerWidget::updateHdr() {
#ifdef MONTAGE_HDR_VIEWER
    const bool want = hdrWanted_ && hdrPicture_ && !twoUp_ && !image_.isNull();
    if (QWindow* top = window()->windowHandle(); top && top != watchedWindow_) {
        // Moved to another display: one that said no may say yes there.
        disconnect(screenWatch_);
        watchedWindow_ = top;
        screenWatch_ = connect(top, &QWindow::screenChanged, this, [this] {
            if (surface_ || hdrStatus_.isEmpty()) return;
            hdrStatus_.clear();
            updateHdr();
            // Asked again a moment later, and later still: a Wayland compositor may say what it prefers for the window
            // on its new output only after the window has entered it, and a window asked to go full screen on another
            // display gets there only once it has drawn a frame of the new size.
            for (int later : {500, 2000})
                QTimer::singleShot(later, this, [this] {
                    if (surface_ || hdrStatus_.isEmpty()) return;
                    hdrStatus_.clear();
                    updateHdr();
                });
        });
    }
    if (want && !surface_ && hdrStatus_.isEmpty()) {
        auto* s = new HdrSurface(this);
        // Asked about the viewer's display (before it is placed inside the viewer, a new window sits on the main one).
        s->setScreen(screen());
        s->setGeometry(QRect(mapToGlobal(QPoint(0, 0)), size()));
        QString why;
        if (!s->probe(&why)) {
            delete s;
            hdrStatus_ = why;
            lastStatus_ = hdrStatus_, lastShowing_ = false, lastHeadroom_ = 1, lastWanted_ = hdrWanted_;
            emit hdrChanged();
            return;
        }
        surface_ = s;
        container_ = QWidget::createWindowContainer(s, this);
        container_->setObjectName(QStringLiteral("hdrSurface"));
        container_->setGeometry(rect());
        container_->setFocusPolicy(Qt::NoFocus);
        connect(s, &HdrSurface::displayChanged, this, [this] {
            if (surface_ && !surface_->hdrActive()) {
                hdrStatus_ = surface_->problem().isEmpty() ? tr("This display does not show HDR") : surface_->problem();
                dropHdrSurface();
            }
            updateHdr();
        });
        if (!overlayTimer_) {
            // Repaints send the viewer's drawing to the surface as they happen; this catches any a covered widget is not
            // given, a few times a second, uploading only what changed.
            overlayTimer_ = new QTimer(this);
            overlayTimer_->setInterval(250);
            connect(overlayTimer_, &QTimer::timeout, this, [this] { refreshOverlay(false); });
        }
    }
    if (container_) container_->setVisible(want && surface_ && surface_->hdrActive());
    if (hdrShowing()) {
        surface_->setPicture(hdrPicture_, imageRect());
        if (lastOverlay_.isNull()) refreshOverlay(true);  // (just shown; after that repaints send it)
        if (overlayTimer_ && !overlayTimer_->isActive()) overlayTimer_->start();
    } else if (overlayTimer_) {
        overlayTimer_->stop();
    }
#endif
    // Said when what shows changed (not for every picture).
    const bool showing = hdrShowing();
    const double headroom = hdrHeadroom();
    if (showing != lastShowing_ || headroom != lastHeadroom_ || hdrStatus_ != lastStatus_ || hdrWanted_ != lastWanted_) {
        lastShowing_ = showing, lastHeadroom_ = headroom, lastStatus_ = hdrStatus_, lastWanted_ = hdrWanted_;
        emit hdrChanged();
    }
}

void ViewerWidget::mousePressEvent(QMouseEvent* e) {
    pressPos_ = e->pos();
    if (lookAround_ && e->button() == Qt::LeftButton && !comparing() && !twoUp_ && imageRect().contains(e->position())) {
        looking_ = true;
        setCursor(Qt::ClosedHandCursor);
        emit lookStarted();
        e->accept();
        return;
    }
    if (comparing() && e->button() == Qt::LeftButton && !image_.isNull() && std::fabs(e->position().x() - dividerX()) <= 6) {
        draggingSplit_ = true;
        setCursor(Qt::SplitHCursor);
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}

void ViewerWidget::mouseReleaseEvent(QMouseEvent* e) {
    if (looking_) {
        looking_ = false;
        setCursor(lookAround_ ? Qt::OpenHandCursor : Qt::ArrowCursor);
        emit lookFinished();
        e->accept();
        return;
    }
    if (draggingSplit_) {
        draggingSplit_ = false;
        unsetCursor();
        e->accept();
        return;
    }
    QWidget::mouseReleaseEvent(e);
}

void ViewerWidget::mouseMoveEvent(QMouseEvent* e) {
    if (looking_) {
        const QRectF r = imageRect();
        if (r.width() > 0 && r.height() > 0)
            emit lookMoved((e->position().x() - pressPos_.x()) / r.width(), (e->position().y() - pressPos_.y()) / r.height());
        return;
    }
    if (draggingSplit_) {
        const QRectF r = imageRect();
        if (r.width() > 0) setSplit((e->position().x() - r.left()) / r.width());
        return;
    }
    if (dragSource_ && (e->buttons() & Qt::LeftButton) &&
        (e->pos() - pressPos_).manhattanLength() > QApplication::startDragDistance())
        emit dragRequested();
}

// ---------------------------------------------------------------------------
// ScrubBar

ScrubBar::ScrubBar(QWidget* parent) : QWidget(parent) {
    setFixedHeight(18);
    setCursor(Qt::PointingHandCursor);
}

void ScrubBar::setRange(FrameTime duration) {
    duration_ = std::max<FrameTime>(1, duration);
    update();
}

void ScrubBar::setPosition(FrameTime t) {
    pos_ = t;
    update();
}

void ScrubBar::setMarks(FrameTime in, FrameTime out) {
    in_ = in;
    out_ = out;
    update();
}

void ScrubBar::setMarkers(std::vector<FrameTime> markers) {
    markers_ = std::move(markers);
    update();
}

void ScrubBar::setWaveform(std::shared_ptr<const Peaks> peaks, double secondsPerFrame) {
    if (peaks && peaks->minmax.empty()) peaks = nullptr;
    if (secondsPerFrame <= 0) secondsPerFrame = 1.0 / 30;
    if (peaks == peaks_ && secondsPerFrame == secondsPerFrame_) return;
    peaks_ = std::move(peaks);
    secondsPerFrame_ = secondsPerFrame;
    setFixedHeight(peaks_ ? 40 : 18);
    update();
}

FrameTime ScrubBar::frameAt(int x) const {
    double u = std::clamp(double(x - 4) / std::max(1, width() - 8), 0.0, 1.0);
    return FrameTime(std::llround(u * double(duration_)));
}

void ScrubBar::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), theme::kPanel);
    int w = width() - 8;
    auto xOf = [&](FrameTime t) { return 4 + int(double(t) / double(duration_) * w); };
    if (peaks_) {
        // Each pixel column shows the loudest swing of the audio under it.
        const double rate = peaks_->sampleRate, perBucket = peaks_->samplesPerBucket;
        const size_t buckets = peaks_->minmax.size() / 2;
        const double mid = height() / 2.0, half = height() / 2.0 - 2;
        p.fillRect(QRect(4, 1, w, height() - 2), theme::kWindow);
        p.setPen(QColor(theme::kAudioClip.red(), theme::kAudioClip.green(), theme::kAudioClip.blue(), 200));
        for (int x = 0; x < w; ++x) {
            double fA = double(x) / w * double(duration_), fB = double(x + 1) / w * double(duration_);
            size_t bA = size_t(fA * secondsPerFrame_ * rate / perBucket);
            size_t bB = std::max(bA + 1, size_t(fB * secondsPerFrame_ * rate / perBucket));
            if (bA >= buckets) break;
            bB = std::min(bB, buckets);
            float lo = 0, hi = 0;
            for (size_t b = bA; b < bB; ++b) {
                lo = std::min(lo, peaks_->minmax[b * 2]);
                hi = std::max(hi, peaks_->minmax[b * 2 + 1]);
            }
            int y1 = int(mid - std::min(1.0f, hi) * half), y2 = int(mid - std::max(-1.0f, lo) * half);
            p.drawLine(4 + x, y1, 4 + x, std::max(y1, y2));
        }
    } else {
        p.fillRect(QRect(4, height() / 2 - 2, w, 4), theme::kBorder);
    }
    if (in_ >= 0 || out_ >= 0) {
        int a = xOf(std::max<FrameTime>(0, in_)), b = xOf(out_ >= 0 ? out_ : duration_);
        p.fillRect(QRect(a, 2, std::max(1, b - a), height() - 4), QColor(61, 139, 255, 80));
    }
    p.setPen(theme::kSnap);
    for (FrameTime m : markers_) p.drawLine(xOf(m), 2, xOf(m), 7);
    int x = xOf(pos_);
    p.setPen(QPen(theme::kPlayhead, 2));
    p.drawLine(x, 1, x, height() - 1);
}

void ScrubBar::mousePressEvent(QMouseEvent* e) { emit seekRequested(frameAt(e->pos().x())); }

void ScrubBar::mouseMoveEvent(QMouseEvent* e) {
    if (e->buttons() & Qt::LeftButton) emit seekRequested(frameAt(e->pos().x()));
}

// ---------------------------------------------------------------------------
// MonitorPanel

namespace {
QToolButton* tool(QWidget* parent, const QString& text, const QString& tip, const char* icon = nullptr) {
    auto* b = new QToolButton(parent);
    if (icon) b->setIcon(theme::icon(icon));
    else b->setText(text);
    b->setToolTip(tip);
    b->setAutoRaise(true);
    return b;
}
}  // namespace

MonitorPanel::MonitorPanel(Mode mode, EditorState* state, PlaybackController* controller, QWidget* parent)
    : QWidget(parent), mode_(mode), state_(state), controller_(controller) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(2, 2, 2, 2);
    lay->setSpacing(2);
    viewer_ = new ViewerWidget(this);
    viewer_->setPlaceholder(mode == Mode::Source ? tr("Double-click a clip in the Media bin to view it here")
                                                 : tr("Program"));
    lay->addWidget(viewer_, 1);
    scrub_ = new ScrubBar(this);
    lay->addWidget(scrub_);
    // To a screen reader: the monitor, with where it is and its marks.
    access::describe(viewer_, {QAccessible::Graphic, [this] { return mode_ == Mode::Source ? tr("Source monitor") : tr("Program monitor"); },
                               [this] { return accessibleSummary(); }, {}});
    access::describe(scrub_, {QAccessible::Slider, [this] { return tr("Position"); }, [this] { return timecode_->text(); }, {}});

    // One line of controls however narrow the monitor is docked: what there is no room for goes behind "»", the marks,
    // the transport and the timecode last of all.
    auto* bar = new OverflowBar(this);
    bar->setObjectName(QStringLiteral("monitorControls"));
    timecode_ = new QLineEdit(this);
    timecode_->setFont(theme::monoFont(10));
    timecode_->setFixedWidth(100);
    timecode_->setAlignment(Qt::AlignCenter);
    timecode_->setToolTip(tr("Current time — type a timecode, +frames or seconds (e.g. 2.5s) and press Enter"));
    timecode_->setStyleSheet(QString("color: %1; background: transparent; border: none;").arg(theme::kAccent.name()));
    bar->add(timecode_);
    bar->addStretch();

    auto* inBtn = tool(this, QString(), tr("Mark In (I)"), "mark-in");
    auto* outBtn = tool(this, QString(), tr("Mark Out (O)"), "mark-out");
    auto* goIn = tool(this, QString(), tr("Go to In (Shift+I)"), "to-in");
    auto* back = tool(this, QString(), tr("Step Back (Left)"), "step-back");
    playButton_ = tool(this, QString(), tr("Play / Pause (Space)"), "play");
    auto* fwd = tool(this, QString(), tr("Step Forward (Right)"), "step-forward");
    auto* goOut = tool(this, QString(), tr("Go to Out (Shift+O)"), "to-out");
    for (QToolButton* b : {inBtn, outBtn, goIn, back, playButton_, fwd, goOut}) bar->add(b, b == goIn || b == goOut ? 1 : 0);
    connect(inBtn, &QToolButton::clicked, this, &MonitorPanel::markIn);
    connect(outBtn, &QToolButton::clicked, this, &MonitorPanel::markOut);
    connect(goIn, &QToolButton::clicked, this, &MonitorPanel::goToIn);
    connect(goOut, &QToolButton::clicked, this, &MonitorPanel::goToOut);
    connect(back, &QToolButton::clicked, controller_, [this] { controller_->step(-1); });
    connect(fwd, &QToolButton::clicked, controller_, [this] { controller_->step(1); });
    connect(playButton_, &QToolButton::clicked, controller_, &PlaybackController::togglePlay);

    if (mode == Mode::Source) {
        auto* ins = tool(this, tr("Insert"), tr("Insert into the timeline at the playhead (,)"));
        auto* ovr = tool(this, tr("Overwrite"), tr("Overwrite onto the timeline at the playhead (.)"));
        bar->addSpace(8);
        bar->add(ins, 2);
        bar->add(ovr, 2);
        connect(ins, &QToolButton::clicked, this, [this] { state_->insertFromSource(false); });
        connect(ovr, &QToolButton::clicked, this, [this] { state_->insertFromSource(true); });
        viewer_->setDragSource(true);
        connect(viewer_, &ViewerWidget::dragRequested, this, [this] {
            if (!state_->sourceMedia()) return;
            auto* mime = new QMimeData;
            mime->setData("application/x-montage-media",
                          QString("%1:%2:%3").arg(state_->sourceMedia()).arg(state_->sourceIn()).arg(state_->sourceOut()).toUtf8());
            auto* drag = new QDrag(this);
            drag->setMimeData(mime);
            if (!viewer_->image().isNull())
                drag->setPixmap(QPixmap::fromImage(viewer_->image().scaledToWidth(120, Qt::SmoothTransformation)));
            drag->exec(Qt::CopyAction);
        });
    } else {
        auto* lift = tool(this, tr("Lift"), tr("Lift In–Out from targeted tracks (;)"));
        auto* extract = tool(this, tr("Extract"), tr("Extract In–Out and close the gap (')"));
        auto* safe = tool(this, tr("Safe"), tr("Show title / action safe guides"));
        safe->setCheckable(true);
        auto* loop = tool(this, tr("Loop"), tr("Loop playback between In and Out"));
        loop->setObjectName(QStringLiteral("programLoop"));
        loop->setCheckable(true);
        auto* still = tool(this, QString(), tr("Export Frame..."), "still");
        auto* proxy = tool(this, tr("Proxy"), tr("Play back with proxy media where available (exports always use originals)"));
        proxy->setCheckable(true);
        auto* cc = tool(this, tr("CC"), tr("Show captions (the first visible caption track)"));
        cc->setCheckable(true);
        cc->setObjectName("showCaptions");
        bar->addSpace(8);
        const std::pair<QToolButton*, int> tools[] = {{lift, 6}, {extract, 6}, {safe, 8}, {loop, 4}, {proxy, 9}, {cc, 3}, {still, 5}};
        for (const auto& [b, givesWay] : tools) bar->add(b, givesWay);
        connect(proxy, &QToolButton::toggled, this, [this](bool on) { controller_->setUseProxies(on); });
        connect(cc, &QToolButton::toggled, this, [this](bool on) {
            controller_->setShowCaptions(on);
            appSettings().setValue("program/showCaptions", on);
        });
        cc->setChecked(appSettings().value("program/showCaptions", true).toBool());
        connect(lift, &QToolButton::clicked, this, [this] {
            const Sequence* s = state_->sequence();
            if (!s) return;
            FrameTime a = s->inPoint, b = s->outPoint >= 0 ? s->outPoint + 1 : -1;
            state_->apply(tr("Lift"), [a, b](Project& p, Sequence& sq) { return edit::liftRange(p, sq, a, b, allTracks(sq)); });
        });
        connect(extract, &QToolButton::clicked, this, [this] {
            const Sequence* s = state_->sequence();
            if (!s) return;
            FrameTime a = s->inPoint, b = s->outPoint >= 0 ? s->outPoint + 1 : -1;
            state_->apply(tr("Extract"), [a, b](Project& p, Sequence& sq) { return edit::extractRange(p, sq, a, b, allTracks(sq)); });
        });
        connect(safe, &QToolButton::toggled, viewer_, &ViewerWidget::setSafeMargins);
        connect(loop, &QToolButton::toggled, this, [this](bool on) { controller_->setLoop(on); });
        connect(still, &QToolButton::clicked, this, &MonitorPanel::exportFrameRequested);
        resolution_ = new QComboBox(this);
        resolution_->setObjectName(QStringLiteral("playbackResolution"));
        resolution_->addItem(tr("Automatic"), 0.0);
        resolution_->addItem(tr("Full"), 1.0);
        resolution_->addItem(tr("1/2"), 0.5);
        resolution_->addItem(tr("1/4"), 0.25);
        resolution_->addItem(tr("1/8"), 0.125);
        resolution_->setToolTip(tr("Playback resolution (paused frames always render at full quality). Automatic lowers it while frames are "
                                   "late, and raises it again when there is time to spare"));
        // (Automatic keeps rendered previews at a half, where it starts.)
        auto takeResolution = [this] {
            const double scale = resolution_->currentData().toDouble();
            controller_->setAutomaticScale(scale <= 0);
            controller_->setPreviewScale(scale > 0 ? scale : 0.5);
        };
        const double chosen = appSettings().value("program/resolution", 0).toDouble();
        for (int i = 0; i < resolution_->count(); ++i)
            if (resolution_->itemData(i).toDouble() == chosen) resolution_->setCurrentIndex(i);
        takeResolution();
        connect(resolution_, &QComboBox::currentIndexChanged, this, [this, takeResolution] {
            takeResolution();
            appSettings().setValue("program/resolution", resolution_->currentData().toDouble());
        });
        // The playback figures over the picture (Playback menu), bottom left.
        viewer_->addOverlay([this](QPainter& p, const QRectF& r) {
            const QString text = figures_ ? figuresText() : QString();
            if (text.isEmpty()) return;
            const QRectF at = p.fontMetrics().boundingRect(r.adjusted(14, 14, -14, -14).toRect(), Qt::AlignLeft | Qt::AlignBottom, text);
            p.fillRect(at.adjusted(-6, -3, 6, 3), QColor(0, 0, 0, 170));
            p.setPen(Qt::white);
            p.drawText(at, Qt::AlignLeft | Qt::AlignVCenter, text);
        });
        bar->add(resolution_, 2);
    }
    if (mode == Mode::Source) controller_->setAutomaticScale(true);
    // (Automatic draws no more pixels than the monitor shows.)
    controller_->shownBy(viewer_, [v = viewer_] { return v->shownWidth(); });
    // Exposure checks on either monitor.
    exposure_ = new QComboBox(this);
    exposure_->setObjectName(QStringLiteral("exposureView"));
    exposure_->addItem(tr("Exposure: Off"));
    exposure_->addItem(tr("Zebras 100 %"));
    exposure_->addItem(tr("Zebras 70 %"));
    exposure_->addItem(tr("False Colour"));
    exposure_->addItem(tr("Out of Gamut: Rec.709"));
    exposure_->addItem(tr("Out of Gamut: P3"));
    exposure_->setToolTip(tr("Zebra stripes over clipping (or skin-tone exposure), or false colour by brightness: purple crushed, "
                             "blue near black, green 18 % grey, pink a stop over, yellow near clipping, red clipped; or "
                             "magenta stripes over colours a Rec.709 or P3 delivery cannot show"));
    connect(exposure_, &QComboBox::currentIndexChanged, viewer_, &ViewerWidget::setExposureView);
    bar->add(exposure_, 10);
    // Focus peaking on either monitor: on and off, and from its menu its colour, how sensitive, and where the edges
    // are found (remembered for both monitors).
    peaking_ = new QToolButton(this);
    peaking_->setObjectName(QStringLiteral("focusPeaking"));
    peaking_->setIcon(theme::icon("peaking"));
    peaking_->setAutoRaise(true);
    peaking_->setCheckable(true);
    peaking_->setPopupMode(QToolButton::MenuButtonPopup);
    peaking_->setAccessibleName(tr("Focus peaking"));
    peaking_->setToolTip(tr("Focus peaking: the edges in focus marked in colour over the picture (its menu sets the colour, how "
                            "sensitive it is, and whether edges are found at the monitor's size or in the picture's own pixels)"));
    {
        QSettings st = appSettings();
        const auto& colours = peakingColours();
        const int colour = std::clamp(st.value("monitor/peakingColour", 0).toInt(), 0, int(colours.size()) - 1);
        viewer_->setPeakingColour(colours[size_t(colour)].first);
        viewer_->setPeakingSensitivity(st.value("monitor/peakingSensitivity", 1).toInt());
        viewer_->setPeakingAtMonitorSize(st.value("monitor/peakingAtMonitorSize", true).toBool());
        auto* menu = new QMenu(peaking_);
        menu->setObjectName(QStringLiteral("focusPeakingMenu"));
        menu->addSection(tr("Colour"));
        auto* colourGroup = new QActionGroup(menu);
        for (int i = 0; i < int(colours.size()); ++i) {
            QPixmap swatch(12, 12);
            swatch.fill(colours[size_t(i)].first);
            QAction* a = menu->addAction(QIcon(swatch), tr(colours[size_t(i)].second));
            a->setObjectName(QStringLiteral("peakingColour%1").arg(i));
            a->setCheckable(true);
            a->setChecked(i == colour);
            colourGroup->addAction(a);
            connect(a, &QAction::triggered, this, [this, i] {
                viewer_->setPeakingColour(peakingColours()[size_t(i)].first);
                appSettings().setValue("monitor/peakingColour", i);
            });
        }
        menu->addSection(tr("Sensitivity"));
        auto* sensitivityGroup = new QActionGroup(menu);
        const char* levels[] = {QT_TR_NOOP("Low (the crispest edges only)"), QT_TR_NOOP("Medium"), QT_TR_NOOP("High")};
        for (int i = 0; i < 3; ++i) {
            QAction* a = menu->addAction(tr(levels[i]));
            a->setObjectName(QStringLiteral("peakingSensitivity%1").arg(i));
            a->setCheckable(true);
            a->setChecked(i == viewer_->peakingSensitivity());
            sensitivityGroup->addAction(a);
            connect(a, &QAction::triggered, this, [this, i] {
                viewer_->setPeakingSensitivity(i);
                appSettings().setValue("monitor/peakingSensitivity", i);
            });
        }
        menu->addSection(tr("Found"));
        auto* sizeGroup = new QActionGroup(menu);
        for (bool monitorSize : {true, false}) {
            QAction* a = menu->addAction(monitorSize ? tr("At the Monitor's Size") : tr("At 1:1 (the Picture's Own Pixels)"));
            a->setObjectName(monitorSize ? QStringLiteral("peakingAtMonitorSize") : QStringLiteral("peakingAtFullSize"));
            a->setCheckable(true);
            a->setChecked(monitorSize == viewer_->peakingAtMonitorSize());
            sizeGroup->addAction(a);
            connect(a, &QAction::triggered, this, [this, monitorSize] {
                viewer_->setPeakingAtMonitorSize(monitorSize);
                appSettings().setValue("monitor/peakingAtMonitorSize", monitorSize);
            });
        }
        peaking_->setMenu(menu);
    }
    connect(peaking_, &QToolButton::toggled, viewer_, &ViewerWidget::setFocusPeaking);
    bar->add(peaking_, 7);
    bar->addStretch();
    durationLabel_ = new QLabel(this);
    durationLabel_->setFont(theme::monoFont(9));
    durationLabel_->setStyleSheet(QString("color: %1;").arg(theme::kTextDim.name()));
    bar->add(durationLabel_, 3);
    hdrBadge_ = new QLabel(QStringLiteral("HDR"), this);
    hdrBadge_->setObjectName(QStringLiteral("hdrBadge"));
    hdrBadge_->setStyleSheet(QStringLiteral("color: #111; background: #f0c040; border-radius: 3px; padding: 0 4px; font-weight: 600;"));
    hdrBadge_->hide();
    bar->add(hdrBadge_);
    if (mode == Mode::Source) {
        // Live (setLiveFeed): on while a feed is watched; off, the recording so far is scrubbed and played as media.
        auto* badge = new QToolButton(this);
        badge->setObjectName(QStringLiteral("liveBadge"));
        badge->setText(tr("LIVE"));
        badge->setCheckable(true);
        badge->setChecked(true);
        badge->setAutoRaise(true);
        badge->setStyleSheet(QStringLiteral("QToolButton { color: #888; font-weight: 600; padding: 0 4px; border-radius: 3px; }"
                                            "QToolButton:checked { color: white; background: #c62828; }"));
        badge->hide();
        {
            // (its place kept while hidden: going live must not widen a narrow monitor, and with it the window)
            QSizePolicy keep = badge->sizePolicy();
            keep.setRetainSizeWhenHidden(true);
            badge->setSizePolicy(keep);
        }
        bar->add(badge);
        liveBadge_ = badge;
        connect(badge, &QToolButton::toggled, this, [this](bool on) {
            if (!live_) return;
            if (on) {
                controller_->pause();
                liveShown_ = -1;
                liveTick();
                emit liveChanged();  // (live again: the multiviewer's tally)
            } else {
                viewer_->setImage(QImage());
                viewer_->setHdrPicture(nullptr);
                emit liveChanged();  // (the recording so far, as media)
                controller_->requestFrame();
                refresh();
            }
        });
        liveTimer_ = new QTimer(this);
        liveTimer_->setInterval(40);
        connect(liveTimer_, &QTimer::timeout, this, &MonitorPanel::liveTick);
        // Its sound's meters, at the picture's right edge: green, then yellow from -18 dBFS and red from -6.
        viewer_->addOverlay([this](QPainter& p, const QRectF& r) {
            if (!liveShowing() || livePeaks_.empty()) return;
            const int n = std::min<int>(16, int(livePeaks_.size()));
            const double w = std::clamp(r.width() / 80, 3.0, 8.0), gap = std::max(1.0, w / 3);
            const double h = r.height() * 0.6, bottom = r.bottom() - r.height() * 0.05;
            double x = r.right() - 6 - n * (w + gap);
            p.save();
            p.fillRect(QRectF(x - gap, bottom - h - gap, n * (w + gap) + gap, h + 2 * gap), QColor(0, 0, 0, 150));
            auto at = [h](double db) { return std::clamp((db + 60) / 60, 0.0, 1.0) * h; };
            for (int c = 0; c < n; ++c, x += w + gap) {
                const double db = livePeaks_[size_t(c)] > 0 ? 20 * std::log10(double(livePeaks_[size_t(c)])) : -100;
                const double lit = at(db), yellow = at(-18), red = at(-6);
                p.fillRect(QRectF(x, bottom - std::min(lit, yellow), w, std::min(lit, yellow)), QColor(60, 200, 90));
                if (lit > yellow) p.fillRect(QRectF(x, bottom - std::min(lit, red), w, std::min(lit, red) - yellow), QColor(230, 200, 40));
                if (lit > red) p.fillRect(QRectF(x, bottom - lit, w, lit - red), QColor(230, 50, 40));
            }
            p.restore();
        });
    }
    lay->addWidget(bar);

    connect(scrub_, &ScrubBar::seekRequested, controller_, &PlaybackController::seek);
    connect(scrub_, &ScrubBar::seekRequested, this, [this] {
        if (liveShowing()) liveBadge_->setChecked(false);  // (into the recording so far)
    });
    connect(controller_, &PlaybackController::frameRendered, viewer_, [this](const QImage& img, FrameTime t) {
        if (mode_ == Mode::Source && (!state_->sourceMedia() || liveShowing())) return;
        viewer_->setImage(img, t);
    });
    // Conform Check's reference wiped beside the picture: each reference frame comes just before its own frame.
    connect(controller_, &PlaybackController::referenceFrameRendered, viewer_, [this](const QImage& img, FrameTime) {
        if (controller_->conformView().on() && controller_->conformView().mode == ConformViewMode::Wipe) viewer_->setCompare(img, tr("Reference"));
    });
    connect(controller_, &PlaybackController::scopeFrameRendered, viewer_,
            [this](const QImage& img, FrameTime t, const QString& space, double) { viewer_->setSignal(img, t, space); });
    connect(controller_, &PlaybackController::hdrFrameRendered, viewer_, [this](HdrPicturePtr picture, FrameTime) {
        if (mode_ == Mode::Source && (!state_->sourceMedia() || liveShowing())) return;
        viewer_->setHdrPicture(std::move(picture));
    });
    // The HDR viewer's pictures through its display's calibration for PQ (applied as they are rendered).
    auto hdrCalibration = [this] {
        controller_->setHdrCalibration(viewer_->hdrViewer() ? DisplayCalibration::instance().screenLut(viewer_->screen(), true) : nullptr,
                                       viewer_->hdrSdrWhiteNits());
    };
    connect(&DisplayCalibration::instance(), &DisplayCalibration::changed, this, hdrCalibration);
    connect(viewer_, &ViewerWidget::displayMoved, this, hdrCalibration);
    connect(viewer_, &ViewerWidget::hdrChanged, this, [this, hdrCalibration] {
        hdrCalibration();
        controller_->setHdrHeadroom(viewer_->hdrHeadroom());
        // HDR light is only rendered while it can be shown.
        controller_->setHdrOutput(viewer_->hdrViewer() && viewer_->hdrStatus().isEmpty());
        hdrBadge_->setVisible(viewer_->hdrShowing());
        hdrBadge_->setToolTip(tr("Showing HDR: this display goes to %1 times SDR white").arg(viewer_->hdrHeadroom(), 0, 'f', 1));
    });
    connect(controller_, &PlaybackController::positionChanged, this, [this] { refresh(); });
    connect(controller_, &PlaybackController::playingChanged, this, [this](bool playing) {
        playButton_->setIcon(theme::icon(playing ? "pause" : "play"));
    });
    connect(timecode_, &QLineEdit::returnPressed, this, [this] {
        const Sequence* s = controller_->sequence();
        FrameTime t = 0;
        QString text = timecode_->text().trimmed();
        // (a leader's "-0+03" in feet and frames is a place, not a step back)
        const bool feet = counterDisplay() != Counter::Timecode && text.mid(1).contains('+');
        bool relative = text.startsWith('+') || (text.startsWith('-') && !feet);
        if (relative && parseCounterString(s, text.mid(1), t, true)) controller_->seek(controller_->position() + (text.startsWith('-') ? -t : t));
        else if (!relative && parseCounterString(s, text, t)) controller_->seek(t);
        refresh();
        viewer_->setFocus();
    });
    connect(state_, &EditorState::projectChanged, this, &MonitorPanel::refresh);
    connect(state_, &EditorState::sourceChanged, this, &MonitorPanel::refresh);
    if (mode_ == Mode::Source) connect(state_, &EditorState::mediaReady, this, [this] { refresh(); });
    if (mode_ == Mode::Program) {
        // Look around: dragging the picture of a selected Reframe 360° clip pans and tilts its view, one undo step a
        // drag; when the view is keyed, the drag keys it at the playhead.
        connect(state_, &EditorState::selectionChanged, this, &MonitorPanel::updateLookAround);
        connect(state_, &EditorState::projectChanged, this, &MonitorPanel::updateLookAround);
        connect(controller_, &PlaybackController::positionChanged, this, &MonitorPanel::updateLookAround);
        connect(viewer_, &ViewerWidget::lookStarted, this, [this] {
            const Sequence* s = state_->sequence();
            const Clip* c = s ? edit::clipById(*s, lookClip_) : nullptr;
            if (!c) return;
            lookAt_ = std::clamp<FrameTime>(controller_->position() - c->start, 0, c->duration - 1);
            for (const Effect& e : c->effects)
                if (e.type == "reframe_360") {
                    lookYaw_ = e.p("yaw", lookAt_), lookPitch_ = e.p("pitch", lookAt_), lookFov_ = e.p("fov", lookAt_, 100);
                    if (e.p("projection", lookAt_) > 0.5) lookFov_ = std::min(lookFov_, 120.0);  // a planet turns slower
                }
            state_->beginGesture(tr("Look Around"));
        });
        connect(viewer_, &ViewerWidget::lookMoved, this, [this](double dx, double dy) {
            if (!state_->inGesture()) return;
            const Sequence* s = state_->sequence();
            const double aspect = s && s->width > 0 ? double(s->height) / s->width : 9.0 / 16;
            // Grabbing the scene: dragging right turns the view left, dragging down tilts it up.
            double yaw = lookYaw_ - dx * lookFov_, pitch = std::clamp(lookPitch_ + dy * lookFov_ * aspect, -90.0, 90.0);
            yaw -= 360 * std::floor((yaw + 180) / 360);
            const Id clip = lookClip_;
            const FrameTime at = lookAt_;
            state_->updateGesture([clip, at, yaw, pitch](Project& p, Sequence& seq) {
                Clip* c = edit::clipById(seq, clip);
                if (!c) return;
                bool keyed = false;
                for (const Effect& e : c->effects)
                    if (e.type == "reframe_360")
                        keyed = (e.params.count("yaw") && e.params.at("yaw").animated()) || (e.params.count("pitch") && e.params.at("pitch").animated());
                edit::setReframe360(p, seq, clip, {yaw, pitch, std::nullopt, std::nullopt, std::nullopt}, keyed ? at : -1);
            });
        });
        connect(viewer_, &ViewerWidget::lookFinished, this, [this] {
            if (state_->inGesture()) state_->endGesture(true);
        });
    }
    refresh();
}

void MonitorPanel::updateLookAround() {
    lookClip_ = 0;
    const Sequence* s = state_->sequence();
    const FrameTime t = controller_->position();
    if (s && !state_->selectedClips().empty()) {
        if (state_->selectedClips().size() > 8) {
            std::unordered_set<Id> atFrame;
            for (TrackRef r : allTracks(*s))
                if (const Clip* c = edit::clipAt(*s, r, t); c && state_->isSelected(c->id))
                    for (const Effect* e : liveEffects(*s, *c))
                        if (e->type == "reframe_360") {
                            atFrame.insert(c->id);
                            break;
                        }
            if (!atFrame.empty())
                for (Id id : state_->selectedClips())
                    if (atFrame.count(id)) lookClip_ = id;
        } else {
            for (Id id : state_->selectedClips())
                if (const Clip* c = edit::clipById(*s, id); c && c->contains(t))
                    for (const Effect* e : liveEffects(*s, *c))
                        if (e->type == "reframe_360") lookClip_ = id;
        }
    }
    if (!state_->inGesture() || !lookClip_) viewer_->setLookAround(lookClip_ != 0);
}

FrameTime MonitorPanel::duration() const {
    const Sequence* s = controller_->sequence();
    if (!s) return 0;
    return s->duration();
}

FrameTime MonitorPanel::inPoint() const {
    if (mode_ == Mode::Source) return state_->sourceIn();
    const Sequence* s = state_->sequence();
    return s ? s->inPoint : -1;
}

FrameTime MonitorPanel::outPoint() const {
    if (mode_ == Mode::Source) return state_->sourceOut();
    const Sequence* s = state_->sequence();
    return s ? s->outPoint : -1;
}

void MonitorPanel::showTrimView(FrameTime left, FrameTime right, const QString& leftLabel, const QString& rightLabel) {
    trimView_ = true;
    trimFrames_[0] = left, trimFrames_[1] = right;
    trimLabels_[0] = leftLabel, trimLabels_[1] = rightLabel;
    if (!viewer_->twoUp()) viewer_->setTwoUp({}, {}, leftLabel, rightLabel);
    if (trimBusy_) trimPending_ = true;
    else renderTrimView();
}

void MonitorPanel::endTrimView() {
    trimView_ = trimPending_ = false;
    viewer_->clearTwoUp();
}

void MonitorPanel::renderTrimView() {
    const std::shared_ptr<const Project> project = controller_->snapshot();
    const Sequence* s = controller_->sequence();
    if (!project || !s) return;
    // Each half at about the size it is shown.
    const double scale = std::clamp(viewer_->width() * viewer_->devicePixelRatioF() / 2.0 / std::max(1, s->width), 0.1, 1.0);
    const Id seq = s->id;
    const bool proxies = controller_->useProxies();
    const FrameTime frames[2] = {trimFrames_[0], trimFrames_[1]};
    const QString labels[2] = {trimLabels_[0], trimLabels_[1]};
    trimBusy_ = true;
    auto* watcher = new QFutureWatcher<std::pair<QImage, QImage>>(this);
    connect(watcher, &QFutureWatcher<std::pair<QImage, QImage>>::finished, this, [this, watcher, labels] {
        const auto images = watcher->result();
        watcher->deleteLater();
        trimBusy_ = false;
        if (!trimView_) return;
        if (trimPending_) {
            trimPending_ = false;
            renderTrimView();  // newer frames wanted: these are already stale
            return;
        }
        viewer_->setTwoUp(images.first, images.second, labels[0], labels[1]);
    });
    watcher->setFuture(QtConcurrent::run([project, seq, frames, scale, proxies] {
        auto one = [&](FrameTime t) -> QImage {
            const Sequence* sq = project->findSequence(seq);
            if (!sq || t < 0 || t >= sq->duration()) return {};
            RenderOptions o;
            o.scale = scale;
            o.useProxies = proxies;
            o.offlineProxies = true;
            o.displaySpace = "rec709";
            const Image img = renderProgramFrame(*project, *sq, t, o);
            QImage out(img.width, img.height, QImage::Format_RGBA8888);
            toRgba8(img, out.bits(), size_t(out.bytesPerLine()));
            return out;
        };
        return std::pair<QImage, QImage>{one(frames[0]), one(frames[1])};
    }));
}

void MonitorPanel::setHdrViewer(bool on) {
    on = on && hdrViewerBuilt();
    viewer_->setHdrViewer(on);
    controller_->setHdrOutput(on && viewer_->hdrStatus().isEmpty());
}

QString MonitorPanel::accessibleSummary() const {
    const Sequence* s = state_->sequence();
    FrameTime in = -1, out = -1;
    if (mode_ == Mode::Source) {
        in = state_->sourceIn();
        out = state_->sourceOut();
    } else if (s) {
        in = s->inPoint;
        out = s->outPoint;
    }
    auto mark = [s](FrameTime t) { return t < 0 ? tr("not set") : timecodeString(s, t); };
    QString summary = tr("%1, In %2, Out %3").arg(timecode_->text(), mark(in), mark(out));
    if (mode_ == Mode::Source && !state_->sourceMedia()) summary = tr("Nothing open");
    if (liveShowing()) summary = tr("Live: %1, %2").arg(liveLabel_, summary);
    return summary;
}

void MonitorPanel::refresh() {
    if (liveShowing()) {
        liveTick();
        return;
    }
    const Sequence* s = controller_->sequence();
    FrameTime d = duration();
    scrub_->setRange(std::max<FrameTime>(d, 1));
    scrub_->setPosition(controller_->position());
    scrub_->setMarks(inPoint(), outPoint());
    if (mode_ == Mode::Program && state_->sequence()) {
        std::vector<FrameTime> m;
        for (const auto& mk : state_->sequence()->markers) m.push_back(mk.t);
        scrub_->setMarkers(m);
    }
    if (mode_ == Mode::Source) updateWaveform();
    if (!timecode_->hasFocus()) timecode_->setText(timecodeString(s, controller_->position()));
    FrameTime in = inPoint(), out = outPoint();
    QString dur = durationString(s, d);
    if (in >= 0 || out >= 0) {
        FrameTime a = std::max<FrameTime>(0, in), b = out >= 0 ? out + 1 : d;
        dur = tr("In–Out %1").arg(durationString(s, std::max<FrameTime>(0, b - a)));
    }
    durationLabel_->setText(dur);
}

void MonitorPanel::updateWaveform() {
    const Sequence* s = controller_->sequence();
    const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
    if (!s || !m || !m->hasAudio || m->path.empty() || m->kind == MediaKind::Image || m->kind == MediaKind::Sequence) {
        scrub_->setWaveform(nullptr, 0);
        return;
    }
    PeaksPtr pk = MediaPool::instance().peaksIfReady(m->path);
    if (!pk && waveformRequested_ != m->path) {  // decoded once in the background; mediaReady brings it in
        waveformRequested_ = m->path;
        state_->startAudioDecode(*m);
    }
    scrub_->setWaveform(pk, 1.0 / s->fpsValue());
}

void MonitorPanel::markIn() {
    if (markLive(true)) return;
    if (mode_ == Mode::Source) state_->setSourceIn(controller_->position());
    else state_->setInPoint(controller_->position());
}

void MonitorPanel::markOut() {
    if (markLive(false)) return;
    if (mode_ == Mode::Source) state_->setSourceOut(controller_->position());
    else state_->setOutPoint(controller_->position());
}

// ---- Live

void MonitorPanel::setLiveFeed(std::shared_ptr<LiveFeed> feed, Id media, const QString& label, bool recording) {
    if (mode_ != Mode::Source || (feed == live_ && media == liveMedia_ && label == liveLabel_ && recording == liveRecording_)) return;
    const bool was = bool(live_);
    live_ = std::move(feed);
    liveMedia_ = live_ ? media : 0;
    liveLabel_ = live_ ? label : QString();
    liveRecording_ = live_ && recording;
    liveShown_ = -1;
    livePeaks_.clear();
    liveBadge_->setVisible(bool(live_));
    liveBadge_->setToolTip(live_ ? tr("Watching %1 live (off: the recording so far)").arg(label) : QString());
    {
        const QSignalBlocker block(liveBadge_);
        liveBadge_->setChecked(true);
    }
    if (live_) {
        controller_->pause();
        liveTimer_->start();
        liveTick();
    } else {
        liveTimer_->stop();
        if (was) {
            viewer_->setImage(QImage());
            viewer_->setHdrPicture(nullptr);
            controller_->requestFrame();
        }
        refresh();
    }
    if (was || live_) emit liveChanged();
}

void MonitorPanel::setLiveMedia(Id media) {
    if (!live_ || media == liveMedia_) return;
    liveMedia_ = media;
    emit liveChanged();
}

bool MonitorPanel::liveShowing() const { return live_ && liveBadge_ && liveBadge_->isChecked(); }

namespace {
// The recording's picture at the active sequence's rate, as the Source monitor's marks are counted.
FrameTime sequenceFrame(const LiveFeed::Now& now, const Sequence* s) {
    if (now.frame < 0 || now.fps <= 0) return -1;
    return FrameTime(std::floor(double(now.frame) / now.fps * (s ? s->fpsValue() : now.fps) + 1e-6));
}
}  // namespace

FrameTime MonitorPanel::liveFrame() const { return live_ ? sequenceFrame(live_->look(), state_->sequence()) : -1; }

bool MonitorPanel::markLive(bool in) {
    if (!liveShowing()) return false;
    const LiveFeed::Now now = live_->look();
    if (!liveMedia_) {
        state_->message(liveRecording_ ? tr("The recording is in the Captures bin a moment after it starts: mark it then")
                                       : tr("%1 cannot be marked live: it is only watched, or its recording comes into the bin when it ends")
                                             .arg(liveLabel_));
        return true;
    }
    const FrameTime t = sequenceFrame(now, state_->sequence());
    if (t < 0) return true;
    if (state_->sourceMedia() != liveMedia_) state_->setSourceMedia(liveMedia_);  // (the recording, its marks)
    // (as long as the recorder has it, ahead of what reading the file finds: cut in at once)
    state_->noteRecordedLength(liveMedia_, double(now.frame + 1) / now.fps);
    if (in) state_->setSourceIn(t);
    else state_->setSourceOut(t);
    return true;
}

void MonitorPanel::liveTick() {
    if (!live_) return;
    const LiveFeed::Now now = live_->look();
    livePeaks_ = now.peaks;
    if (!liveBadge_->isChecked()) return;
    if (now.pictures > 0 && now.pictures != liveShown_ && !liveConverting_) showLivePicture();
    else viewer_->update();  // (the meters)
    const Sequence* s = state_->sequence();
    const FrameTime t = sequenceFrame(now, s);
    scrub_->setRange(std::max<FrameTime>(t + 1, 1));
    scrub_->setPosition(std::max<FrameTime>(t, 0));
    const bool marked = liveMedia_ && state_->sourceMedia() == liveMedia_;
    const FrameTime in = marked ? state_->sourceIn() : -1, out = marked ? state_->sourceOut() : -1;
    scrub_->setMarks(in, out);
    if (!timecode_->hasFocus()) timecode_->setText(now.timecode.empty() ? (now.running ? tr("LIVE") : tr("Ended")) : QString::fromStdString(now.timecode));
    QString text = now.running ? liveLabel_ : tr("%1 (ended)").arg(liveLabel_);
    if (in >= 0 || out >= 0) {
        const FrameTime a = std::max<FrameTime>(0, in), b = out >= 0 ? out + 1 : t + 1;
        text = tr("In–Out %1").arg(durationString(s, std::max<FrameTime>(0, b - a)));
    } else if (liveMedia_ && t >= 0) {
        text += QStringLiteral(" · ") + durationString(s, t + 1);
    }
    durationLabel_->setText(text);
}

// The feed's newest picture at its own size, scaled down only where the monitor has fewer pixels than it (never below
// 1280 by 720), made ready off this thread (one at a time: pictures that come meanwhile are passed over). An HDR
// feed's is HDR light for the HDR viewer while that shows HDR (through the display's calibration, as a sequence's),
// with its SDR view for everything else, a PQ feed's brightest as its HDR metadata states it.
void MonitorPanel::showLivePicture() {
    liveConverting_ = true;
    const qreal dpr = viewer_->devicePixelRatioF();
    const int maxWidth = std::max(1280, int(std::ceil(viewer_->width() * dpr))), maxHeight = std::max(720, int(std::ceil(viewer_->height() * dpr)));
    const bool hdrShown = controller_->hdrOutput();
    const std::shared_ptr<const Lut3D> calibration = hdrShown ? DisplayCalibration::instance().screenLut(viewer_->screen(), true) : nullptr;
    const double white = viewer_->hdrSdrWhiteNits();
    const std::shared_ptr<LiveFeed> feed = live_;
    const int64_t after = liveShown_;
    QPointer<MonitorPanel> self(this);
    QThreadPool::globalInstance()->start([self, feed, maxWidth, maxHeight, after, hdrShown, calibration, white] {
        LiveFeed::Full full = feed->full(maxWidth, maxHeight, after);
        QImage view = full.picture;
        HdrPicturePtr hdr;
        if (const ColorSpace* space = full.light.empty() ? nullptr : findColorSpace(full.space)) {
            if (hdrShown) {
                auto pic = std::make_shared<HdrPicture>();
                pic->width = full.light.width;
                pic->height = full.light.height;
                // (a PQ feed's peak as its HDR metadata states it, else 1000 nits)
                const double peak = hdrStatedPeakNits(full.masteringMaxNits, full.maxCll);
                pic->contentPeak = hdrContentPeak(*space, peak);
                pic->transfer = space->transfer;
                pic->mastering = hdrMasteringPrimaries(*space);
                pic->maxCll = full.maxCll, pic->maxFall = full.maxFall;
                hdrViewImage(full.light, *space, peak, pic->contentPeak, pic->rgba);  // (rolled off as drawn)
                if (calibration) calibrateHdrPicture(pic->rgba, pic->width, pic->height, *calibration, white);
                hdr = std::move(pic);
            }
            convertColor(full.light, *space, rec709Space());
            view = QImage(full.light.width, full.light.height, QImage::Format_RGBA8888);
            toRgba8(full.light, view.bits(), size_t(view.bytesPerLine()));
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, feed, pictures = full.pictures, view, hdr] {
            if (self) self->livePictureReady(feed, pictures, view, hdr);
        }, Qt::QueuedConnection);
    });
}

void MonitorPanel::livePictureReady(const std::shared_ptr<LiveFeed>& feed, int64_t pictures, const QImage& view, HdrPicturePtr hdr) {
    liveConverting_ = false;
    if (feed != live_ || !liveShowing() || pictures <= 0 || view.isNull()) return;  // (another feed's by now, or no newer picture)
    liveShown_ = pictures;
    viewer_->setImage(view);
    viewer_->setHdrPicture(std::move(hdr));
}

void MonitorPanel::goToIn() {
    if (inPoint() >= 0) controller_->seek(inPoint());
}

void MonitorPanel::goToOut() {
    if (outPoint() >= 0) controller_->seek(outPoint());
}

void MonitorPanel::mousePressEvent(QMouseEvent* e) {
    emit activated();
    QWidget::mousePressEvent(e);
}

}  // namespace montage
