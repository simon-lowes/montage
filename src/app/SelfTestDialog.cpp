#include "SelfTestDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFloat16>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>
#include <cstring>

#include "ControlSurface.h"
#include "MainWindow.h"
#include "MonitorPanel.h"
#include "OscControl.h"
#include "PlaybackController.h"
#include "SpeedEditorControl.h"
#include "TangentControl.h"
#include "HdrSurface.h"
#include "audio/AudioDevice.h"
#include "render/HdrView.h"

namespace montage {

namespace {

// A picture brighter than SDR white (four times, PQ), as an HDR sequence gives the HDR viewer.
HdrPicturePtr brightPicture() {
    auto p = std::make_shared<HdrPicture>();
    p->width = 64;
    p->height = 36;
    p->rgba.resize(size_t(p->width) * size_t(p->height) * 4);
    const qfloat16 light(4.0f), one(1.0f);
    uint16_t l = 0, o = 0;
    std::memcpy(&l, &light, sizeof l);
    std::memcpy(&o, &one, sizeof o);
    for (size_t i = 0; i < p->rgba.size(); i += 4) p->rgba[i] = p->rgba[i + 1] = p->rgba[i + 2] = l, p->rgba[i + 3] = o;
    p->contentPeak = 1000.0 / 203;
    p->transfer = Transfer::Pq;
    return p;
}

}  // namespace

SelfTestDialog::SelfTestDialog(MainWindow* window) : QDialog(window), window_(window) {
    setObjectName("hardwareSelfTestDialog");
    setWindowTitle(tr("Hardware Self-Test"));
    auto* intro = new QLabel(tr("Measures what this computer does with Montage: how fast each codec plays at the size chosen, what "
                                "the HDR viewer shows on this display, the audio device's round trip and the control surfaces "
                                "found. The report can be saved and attached to an issue."),
                             this);
    intro->setWordWrap(true);
    size_ = new QComboBox(this);
    size_->setObjectName("selfTestSize");
    size_->addItem(tr("UHD (3840 x 2160)"), QSize(3840, 2160));
    size_->addItem(tr("HD (1920 x 1080)"), QSize(1920, 1080));
    playback_ = new QCheckBox(tr("Playback of each codec"), this);
    playback_->setObjectName("selfTestPlayback");
    playback_->setChecked(true);
    audio_ = new QCheckBox(tr("Audio round trip"), this);
    audio_->setObjectName("selfTestAudio");
    audio_->setChecked(true);
    click_ = new QCheckBox(tr("Send a click to measure it (connect output 1 to input 1 with a cable first)"), this);
    click_->setObjectName("selfTestClick");
    controls_ = new QCheckBox(tr("Control surfaces"), this);
    controls_->setObjectName("selfTestControls");
    controls_->setChecked(true);
    connect(audio_, &QCheckBox::toggled, click_, &QWidget::setEnabled);
    auto* form = new QFormLayout;
    form->addRow(tr("Picture size:"), size_);
    auto* parts = new QVBoxLayout;
    for (QWidget* w : {static_cast<QWidget*>(playback_), static_cast<QWidget*>(audio_), static_cast<QWidget*>(click_),
                       static_cast<QWidget*>(controls_)})
        parts->addWidget(w);
    click_->setContentsMargins(20, 0, 0, 0);
    form->addRow(tr("Measure:"), parts);
    step_ = new QLabel(this);
    step_->setObjectName("selfTestStep");
    bar_ = new QProgressBar(this);
    bar_->setRange(0, 1000);
    bar_->setValue(0);
    text_ = new QPlainTextEdit(this);
    text_->setObjectName("selfTestReport");
    text_->setReadOnly(true);
    text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    text_->setMinimumSize(560, 260);
    run_ = new QPushButton(tr("Run"), this);
    run_->setObjectName("selfTestRun");
    run_->setDefault(true);
    stop_ = new QPushButton(tr("Stop"), this);
    stop_->setObjectName("selfTestStop");
    stop_->setEnabled(false);
    save_ = new QPushButton(tr("Save Report…"), this);
    save_->setObjectName("selfTestSave");
    save_->setEnabled(false);
    copy_ = new QPushButton(tr("Copy"), this);
    copy_->setObjectName("selfTestCopy");
    copy_->setEnabled(false);
    auto* close = new QPushButton(tr("Close"), this);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(run_);
    buttons->addWidget(stop_);
    buttons->addStretch();
    buttons->addWidget(copy_);
    buttons->addWidget(save_);
    buttons->addWidget(close);
    auto* lay = new QVBoxLayout(this);
    lay->addWidget(intro);
    lay->addLayout(form);
    lay->addWidget(step_);
    lay->addWidget(bar_);
    lay->addWidget(text_, 1);
    lay->addLayout(buttons);
    connect(run_, &QPushButton::clicked, this, &SelfTestDialog::start);
    connect(stop_, &QPushButton::clicked, this, &SelfTestDialog::stop);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(copy_, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(QString::fromStdString(report_.file())); });
    connect(save_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Save Self-Test Report"), QDir::home().filePath("montage-selftest.txt"),
                                                          tr("Text files (*.txt)"));
        if (path.isEmpty()) return;
        QString why;
        if (!saveTo(path, &why)) step_->setText(why);
        else step_->setText(tr("Report saved to %1").arg(QDir::toNativeSeparators(path)));
    });
    connect(size_, &QComboBox::currentIndexChanged, this, [this] {
        const QSize s = size_->currentData().toSize();
        width_ = s.width(), height_ = s.height();
    });
    timer_ = new QTimer(this);
    timer_->setInterval(20);
    connect(timer_, &QTimer::timeout, this, &SelfTestDialog::tick);
}

SelfTestDialog::~SelfTestDialog() {
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
    delete player_.data();
    delete viewer_.data();
}

void SelfTestDialog::setPictureSize(int width, int height) { width_ = width & ~1, height_ = height & ~1; }
void SelfTestDialog::setSeconds(double seconds) { seconds_ = seconds; }
void SelfTestDialog::setClick(bool on) { click_->setChecked(on); }

void SelfTestDialog::closeEvent(QCloseEvent* e) {
    stop();
    QDialog::closeEvent(e);
}

selftest::Options SelfTestDialog::options() const {
    selftest::Options o;
    o.width = width_;
    o.height = height_;
    o.seconds = seconds_;
    o.playback = playback_->isChecked();
    o.audio = audio_->isChecked();
    o.click = click_->isChecked();
    o.controls = controls_->isChecked();
    if (auto* program = window_->findChild<PlaybackController*>("programPlayback")) o.gpu = program->gpuRendering();
    // The device chosen in Monitoring, as it is set (its settings left alone); else the system's own, through the first
    // host this build has for it.
    audiodev::Engine& shared = audiodev::Engine::shared();
    if (shared.active()) o.engine = &shared;
    else o.device = shared.settings();
    // What Montage has open is reported as Montage has it, not asked again here.
    if (ControlSurface* s = window_->controlSurface(); s && s->isConnected()) o.midiInUse.push_back(s->surfaceName().toStdString());
    if (TangentControl* t = window_->tangent(); t && t->isEnabled()) o.tangentPort = 0;
    if (SpeedEditorControl* k = window_->speedEditor(); k && k->isConnected()) o.hid = false;
    return o;
}

void SelfTestDialog::progress(const QString& step, double fraction) {
    step_->setText(step);
    bar_->setValue(int(std::lround(std::clamp(fraction, 0.0, 1.0) * 1000)));
}

void SelfTestDialog::startWorker(std::function<void()> work) {
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread([this, work = std::move(work)] {
        work();
        QMetaObject::invokeMethod(this, [this] { workerDone(); }, Qt::QueuedConnection);
    });
}

void SelfTestDialog::workerDone() {
    if (worker_.joinable()) worker_.join();
    auto next = std::move(afterWorker_);
    afterWorker_ = {};
    if (next) next();
}

void SelfTestDialog::start() {
    if (running()) return;
    cancel_ = false;
    running_ = options();
    report_ = selftest::startReport(running_);
    text_->clear();
    run_->setEnabled(false);
    stop_->setEnabled(true);
    save_->setEnabled(false);
    copy_->setEnabled(false);
    progress(tr("Starting"), 0);
    if (!running_.playback) {
        startHdr();
        return;
    }
    folder_ = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/montage-selftest-XXXXXX");
    if (!folder_->isValid()) {
        report_.notes.push_back("Playback not run: no folder could be made for the clips in " + QDir::tempPath().toStdString());
        startHdr();
        return;
    }
    stage_ = Stage::Clips;
    const std::string folder = folder_->path().toStdString();
    // Made, decoded and drawn on a thread of their own (the window stays free); then each played here.
    afterWorker_ = [this] {
        clip_ = 0;
        stage_ = Stage::Playing;
        playNext();
    };
    startWorker([this, folder] {
        auto post = [this](const std::string& s, double f) {
            QMetaObject::invokeMethod(this, [this, s, f] { progress(QString::fromStdString(s), f); }, Qt::QueuedConnection);
        };
        std::vector<selftest::CodecRun> runs = selftest::makeClips(running_, folder, [&](const std::string& s, double f) { post(s, 0.45 * f); }, &cancel_);
        for (size_t i = 0; i < runs.size() && !cancel_; ++i) {
            post("Decoding and drawing the " + runs[i].label + " clip", 0.45 + 0.25 * double(i) / double(runs.size()));
            selftest::timePlayback(runs[i], running_, &cancel_);
        }
        QMetaObject::invokeMethod(this, [this, runs] { report_.codecs = runs; }, Qt::QueuedConnection);
    });
}

void SelfTestDialog::stop() {
    if (!running()) return;
    cancel_ = true;
    stop_->setEnabled(false);
    progress(tr("Stopping"), bar_->value() / 1000.0);
    // (a worker sees it and ends; a clip playing or the HDR viewer is let go at the next tick)
}

void SelfTestDialog::playNext() {
    while (clip_ < report_.codecs.size() && (!report_.codecs[clip_].made || report_.codecs[clip_].frames <= 0)) ++clip_;
    if (cancel_ || clip_ >= report_.codecs.size()) {
        startHdr();
        return;
    }
    const selftest::CodecRun& c = report_.codecs[clip_];
    progress(tr("Playing the %1 clip in a Program monitor").arg(QString::fromStdString(c.label)),
             0.7 + 0.15 * double(clip_) / double(report_.codecs.size()));
    // A player as the Program monitor's: its preview scale and GPU setting, the sound muted.
    auto* program = window_->findChild<PlaybackController*>("programPlayback");
    player_ = new PlaybackController(this);
    player_->setGlobalMute(true);
    if (program) {
        player_->setPreviewScale(program->previewScale());
        player_->setGpuRendering(program->gpuRendering());
    }
    const Project p = selftest::clipProject(c, running_);
    player_->setProject(p, p.activeSequence);
    warm_ = playing_ = false;
    shown_ = 0;
    connect(player_, &PlaybackController::frameRendered, this, [this](const QImage&, FrameTime t) {
        if (playing_) shown_ += t > 0;  // (not the one it is parked on)
        else warm_ = true;
    });
    clock_.start();
    player_->seek(0);
    timer_->start();
}

void SelfTestDialog::tick() {
    if (stage_ == Stage::Playing && player_) {
        selftest::CodecRun& c = report_.codecs[clip_];
        if (!playing_) {
            // Its first frame up (its decoders opened): played from there at normal speed, the frames shown counted.
            if (!warm_ && clock_.elapsed() < 10000 && !cancel_) return;
            playing_ = true;
            shown_ = 0;
            clock_.start();
            player_->play();
            return;
        }
        const double fps = running_.fps.toDouble();
        const Sequence* s = player_->sequence();
        const double length = s ? double(s->duration() - 1) / fps : 0;
        const double elapsed = clock_.elapsed() / 1000.0;
        if (!cancel_ && player_->isPlaying() && elapsed < length) return;
        player_->pause();
        c.playedSeconds = elapsed;
        c.playedShown = shown_;
        c.playedDue = std::max(0, int(std::min(elapsed, length) * fps));
        c.playedScale = player_->previewScale();
        timer_->stop();
        player_->deleteLater();
        player_ = nullptr;
        ++clip_;
        playNext();
        return;
    }
    if (stage_ == Stage::Hdr && viewer_) {
        // Asked to show HDR: what it says once it has settled (or after three seconds).
        const qint64 ms = clock_.elapsed();
        if (!cancel_ && !viewer_->hdrShowing() && ms < 3000 && (ms < 300 || viewer_->hdrStatus().isEmpty())) return;
        selftest::HdrRun& h = report_.hdr;
        h.tried = true;
        h.showing = viewer_->hdrShowing();
        h.shownAs = viewer_->hdrShownAs().toStdString();
        h.why = viewer_->hdrStatus().toStdString();
        h.headroom = viewer_->hdrHeadroom();
        h.sdrWhiteNits = viewer_->hdrSdrWhiteNits();
#ifdef MONTAGE_HDR_VIEWER
        if (HdrSurface* surface = viewer_->hdrSurface()) {
            h.bufferBits = surface->bufferBits();
            const Transfer t = surface->describedTransfer();
            h.transfer = t == Transfer::Pq ? "PQ" : t == Transfer::Hlg ? "HLG" : "";
        }
#endif
        timer_->stop();
        viewer_->setHdrViewer(false);
        viewer_->deleteLater();
        viewer_ = nullptr;
        // The rest on a thread of its own: the round trip (a second or so) and the control surfaces (each given time to
        // answer).
        stage_ = Stage::Rest;
        afterWorker_ = [this] { finish(); };
        startWorker([this] {
            if (running_.audio && !cancel_) {
                QMetaObject::invokeMethod(this, [this] { progress(tr("Measuring the audio round trip"), 0.9); }, Qt::QueuedConnection);
                selftest::AudioRun a = selftest::measureAudio(running_);
                QMetaObject::invokeMethod(this, [this, a] { report_.audio = a; }, Qt::QueuedConnection);
            }
            if (running_.controls && !cancel_) {
                QMetaObject::invokeMethod(this, [this] { progress(tr("Looking for control surfaces"), 0.95); }, Qt::QueuedConnection);
                std::vector<selftest::ControlRun> found = selftest::probeControls(running_);
                QMetaObject::invokeMethod(this, [this, found] { report_.controls = found; }, Qt::QueuedConnection);
            }
        });
    }
}

void SelfTestDialog::startHdr() {
    stage_ = Stage::Hdr;
    report_.hdr.viewerBuilt = hdrViewerBuilt();
    if (cancel_) {
        finish();
        return;
    }
    progress(tr("Asking the HDR viewer what it shows"), 0.86);
    // A viewer of its own, shown a moment with a picture brighter than SDR white (the monitors are left as they are).
    viewer_ = new ViewerWidget(nullptr);
    viewer_->setAttribute(Qt::WA_DeleteOnClose, false);
    viewer_->setWindowTitle(tr("Montage HDR check"));
    viewer_->resize(320, 180);
    viewer_->show();
    viewer_->setHdrPicture(brightPicture());
    viewer_->setHdrViewer(true);
    clock_.start();
    timer_->start();
}

void SelfTestDialog::addAppControls() {
    if (ControlSurface* s = window_->controlSurface(); s && s->isConnected())
        report_.controls.insert(report_.controls.begin(),
                                {"MIDI", s->surfaceName().toStdString(), true,
                                 std::string("open in Montage, speaking ") + (s->protocol() == SurfaceProtocol::Hui ? "HUI" : "Mackie Control")});
    if (TangentControl* t = window_->tangent(); t && t->isEnabled())
        report_.controls.push_back({"Tangent", "Tangent Hub", t->isConnected(),
                                    t->isConnected() ? "connected to Montage (the Hub has greeted it)" : "Montage is waiting for the Hub"});
    if (SpeedEditorControl* k = window_->speedEditor(); k && k->isConnected())
        report_.controls.push_back({"HID", k->deviceName().toStdString(), true, "open in Montage"});
    if (OscControl* osc = window_->oscControl(); osc && osc->isRunning())
        report_.controls.push_back({"OSC", "Montage's OSC port", true, "listening on port " + std::to_string(osc->port())});
}

void SelfTestDialog::finish() {
    if (running_.controls) addAppControls();
    report_.cancelled = cancel_;
    stage_ = Stage::Idle;
    folder_.reset();  // (the clips go with their folder)
    text_->setPlainText(QString::fromStdString(report_.text()));
    progress(cancel_ ? tr("Stopped") : tr("Done"), cancel_ ? bar_->value() / 1000.0 : 1);
    run_->setEnabled(true);
    stop_->setEnabled(false);
    save_->setEnabled(true);
    copy_->setEnabled(true);
    emit finished();
}

bool SelfTestDialog::saveTo(const QString& path, QString* error) const {
    std::string why;
    if (report_.write(path.toStdString(), &why)) return true;
    if (error) *error = QString::fromStdString(why);
    return false;
}

}  // namespace montage
