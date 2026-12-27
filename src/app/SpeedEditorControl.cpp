#include "SpeedEditorControl.h"

#include <QAction>
#include <QApplication>
#include <QFutureWatcher>
#include <QKeyEvent>
#include <QTimer>
#include <QWidget>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>

#include "AfterPaint.h"
#include "EditorState.h"
#include "Keymap.h"
#include "PlaybackController.h"
#include "WorkThreads.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/History.h"

namespace montage {

using speed::Key;

namespace {
constexpr int kDoublePressMs = 400;
constexpr double kLevelStep = 0.5;  // dB a step of the wheel
constexpr qint64 kRetryMs = 30000;  // a device refused is tried again after this

struct Binding {
    Key key;
    const char* what;
    const char* second;  // pressed twice
};
const Binding kBindings[] = {
    {Key::SmartInsert, "Clip/Smart Insert", ""},
    {Key::Append, "Clip/Append at End", ""},
    {Key::RippleOverwrite, "Clip/Ripple Overwrite", ""},
    {Key::CloseUp, "Clip/Close Up", ""},
    {Key::PlaceOnTop, "Clip/Place on Top", ""},
    {Key::SourceOverwrite, "Clip/Overwrite from Source", ""},
    {Key::In, "Sequence/Mark In", "Sequence/Clear In"},
    {Key::Out, "Sequence/Mark Out", "Sequence/Clear Out"},
    {Key::TrimIn, "speed:trim_in", ""},
    {Key::TrimOut, "speed:trim_out", ""},
    {Key::Roll, "speed:roll", "speed:slide"},
    {Key::SlipSource, "speed:slip_source", ""},
    {Key::SlipDest, "speed:slip_dest", ""},
    {Key::TransitionDuration, "speed:transition_duration", ""},
    {Key::Cut, "speed:cut", ""},
    {Key::Dissolve, "speed:dissolve", ""},
    {Key::SmoothCut, "speed:smooth_cut", ""},
    {Key::Escape, "speed:escape", "Edit/Undo"},
    {Key::SyncBin, "Clip/Match Frame", ""},
    {Key::AudioLevel, "speed:audio_level", "Sequence/Add Marker"},
    {Key::FullView, "Playback/Full Screen Program", ""},
    {Key::Transition, "Clip/Apply Default Transition", "Clip/New Title"},
    {Key::Split, "Clip/Add Edit", ""},
    {Key::Snap, "Sequence/Snapping", ""},
    {Key::RippleDelete, "Edit/Ripple Delete", ""},
    {Key::Cam1, "speed:cam1", ""},
    {Key::Cam2, "speed:cam2", ""},
    {Key::Cam3, "speed:cam3", ""},
    {Key::Cam4, "speed:cam4", ""},
    {Key::Cam5, "speed:cam5", ""},
    {Key::Cam6, "speed:cam6", ""},
    {Key::Cam7, "speed:cam7", ""},
    {Key::Cam8, "speed:cam8", ""},
    {Key::Cam9, "speed:cam9", ""},
    {Key::LiveOverwrite, "speed:live_overwrite", ""},
    {Key::VideoOnly, "Clip/Edit Video Only", ""},
    {Key::AudioOnly, "Clip/Edit Audio Only", ""},
    {Key::StopPlay, "speed:play", ""},
    {Key::Source, "speed:source", ""},
    {Key::Timeline, "speed:timeline", ""},
    {Key::Shuttle, "speed:shuttle", ""},
    {Key::Jog, "speed:jog", ""},
    {Key::Scroll, "speed:scroll", ""},
    {Key::Freeze, "Clip/Add Frame Hold", ""},
    {Key::Swap, "Clip/Swap with Next Clip", ""},
    {Key::Insert, "Clip/Insert from Source", ""},
    {Key::Overwrite, "Clip/Overwrite from Source", ""},
    {Key::Replace, "Clip/Replace with Source Clip", ""},
    {Key::FitToFill, "Clip/Fit to Fill", ""},
    {Key::TrimEditor, "speed:roll", ""},
    {Key::Timecode, "speed:timecode", ""},
    {Key::DoubleZero, "speed:double_zero", ""},
    {Key::DurationEnter, "speed:enter", ""},
    {Key::FrameTimecode, "speed:frames_timecode", ""},
    {Key::Camera, "speed:sort_camera", ""},
    {Key::DateTime, "speed:sort_date", ""},
    {Key::ClipName, "speed:sort_name", ""},
};

const Binding* bindingOf(Key k) {
    for (const Binding& b : kBindings)
        if (b.key == k) return &b;
    return nullptr;
}

// Built-in functions and what the settings call them.
const std::pair<const char*, const char*> kBuiltIns[] = {
    {"speed:jog", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Wheel: jog")},
    {"speed:shuttle", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Wheel: shuttle")},
    {"speed:scroll", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Wheel: scroll")},
    {"speed:source", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Source monitor")},
    {"speed:timeline", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Timeline (Program monitor)")},
    {"speed:play", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Stop / play")},
    {"speed:trim_in", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Trim the incoming side (wheel)")},
    {"speed:trim_out", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Trim the outgoing side (wheel)")},
    {"speed:roll", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Roll the edit (wheel)")},
    {"speed:slide", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Slide the clip (wheel)")},
    {"speed:slip_source", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Slip the clip after the edit (wheel)")},
    {"speed:slip_dest", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Slip the clip before the edit (wheel)")},
    {"speed:audio_level", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Audio level (hold, wheel)")},
    {"speed:transition_duration", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Transition length (hold, wheel)")},
    {"speed:cut", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Cut at the edit")},
    {"speed:dissolve", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Dissolve at the edit")},
    {"speed:smooth_cut", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Smooth cut at the edit")},
    {"speed:escape", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "End trimming, slipping or sliding")},
    {"speed:cam1", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 1")},
    {"speed:cam2", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 2")},
    {"speed:cam3", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 3")},
    {"speed:cam4", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 4")},
    {"speed:cam5", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 5")},
    {"speed:cam6", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 6")},
    {"speed:cam7", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 7")},
    {"speed:cam8", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 8")},
    {"speed:cam9", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Multicam angle 9")},
    {"speed:live_overwrite", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Live overwrite (angles cut when stopped too)")},
    {"speed:timecode", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Timecode entry (type it, then DUR ENTER)")},
    {"speed:double_zero", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Timecode entry: 00")},
    {"speed:enter", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Go to the timecode typed (or trim by it)")},
    {"speed:frames_timecode", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Readouts in timecode or feet and frames")},
    {"speed:sort_camera", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Media bin in order of camera")},
    {"speed:sort_date", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Media bin in order of date recorded")},
    {"speed:sort_name", QT_TRANSLATE_NOOP("montage::SpeedEditorControl", "Media bin in order of name")},
};
}  // namespace

SpeedEditorControl::SpeedEditorControl(EditorState* state, QWidget* window, Hooks hooks, QObject* parent)
    : QObject(parent), state_(state), window_(window), hooks_(std::move(hooks)) {
    clock_.start();
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(3000);
    connect(pollTimer_, &QTimer::timeout, this, &SpeedEditorControl::poll);
    authTimer_ = new QTimer(this);
    authTimer_->setSingleShot(true);
    connect(authTimer_, &QTimer::timeout, this, [this] {
        if (device_ && !renew()) authTimer_->start(15000);  // tried again soon (it keeps working a little longer)
    });
    // The lights follow the editor: the angle shown, the edit's transition, switches.
    ledTimer_ = new QTimer(this);
    ledTimer_->setInterval(250);
    connect(ledTimer_, &QTimer::timeout, this, &SpeedEditorControl::refreshLeds);
    deferTimer_ = new QTimer(this);
    deferTimer_->setSingleShot(true);
    deferTimer_->setInterval(kDoublePressMs);
    connect(deferTimer_, &QTimer::timeout, this, [this] {
        const Key k = std::exchange(deferred_, Key::None);
        if (k != Key::None) run(binding(k), k);
    });
    // (it is the window's, not this control's: the control may go first)
    new AfterPaint(window_, [self = QPointer<SpeedEditorControl>(this)] {
        if (!self) return;
        self->drawn_ = true;
        self->poll();
    });
}

SpeedEditorControl::~SpeedEditorControl() {
    // (the device's thread stopped before the object it reports to goes)
    device_.reset();
}

void SpeedEditorControl::setEnabled(bool on) {
    enabled_ = on;
    if (on) {
        refused_.clear();  // (turned on again: everything is tried)
        pollTimer_->start();
        // (a window still to be drawn looks once it is, or as the timer comes round)
        if (drawn_) QTimer::singleShot(0, this, &SpeedEditorControl::poll);
    } else {
        pollTimer_->stop();
        detach();
    }
}

void SpeedEditorControl::poll() {
    if (!enabled_ || device_ || listing_) return;  // (one listing at a time, however long it takes)
    // Listed away from the window's thread: Windows opens every one of the maker's devices for it, and macOS makes a
    // manager of them. Once for both keyboards.
    listing_ = true;
    auto* watcher = new QFutureWatcher<std::vector<HidDeviceInfo>>(this);  // (gone with this: a late answer finds nobody)
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        listing_ = false;
        if (enabled_ && !device_) openOneOf(watcher->result());  // (not turned off or attached to one meanwhile)
    });
    watcher->setFuture(QtConcurrent::run(deviceWork(), [list = hooks_.devices] {
        return list ? list(speed::kVendor, 0) : hidDevices(speed::kVendor);
    }));
}

void SpeedEditorControl::openOneOf(const std::vector<HidDeviceInfo>& listed) {
    // The Speed Editors first, then the Editor Keyboards (the maker's other devices are not for this).
    std::vector<HidDeviceInfo> found;
    for (uint16_t product : {speed::kSpeedEditor, speed::kEditorKeyboard})
        for (const HidDeviceInfo& d : listed)
            if (d.product == product) found.push_back(d);
    // Paths no longer there may be another device next time; ones refused are tried again after a while (the
    // device was busy in another program, or its permission has since been given).
    const qint64 now = clock_.elapsed();
    for (auto it = refused_.begin(); it != refused_.end();) {
        const bool there = std::any_of(found.begin(), found.end(), [&](const HidDeviceInfo& d) { return d.path == it->first; });
        it = there && now - it->second < kRetryMs ? std::next(it) : refused_.erase(it);
    }
    for (const HidDeviceInfo& d : found) {
        if (refused_.count(d.path) || d.isKeyboardOrMouse()) continue;  // (the Editor Keyboard's ordinary keys)
        std::string err;
        // Reports still queued from a device let go are dropped (attach() starts the next generation).
        const uint64_t generation = generation_ + 1;
        auto dev = openHid(
            d.path,
            [this, generation](const uint8_t* data, size_t n) {
                std::vector<uint8_t> report(data, data + n);
                QMetaObject::invokeMethod(
                    this, [this, generation, report] { if (generation == generation_) feed(report); }, Qt::QueuedConnection);
            },
            [this, generation] {
                QMetaObject::invokeMethod(this, [this, generation] { if (generation == generation_) lost(); }, Qt::QueuedConnection);
            },
            &err);
        if (!dev) {
            error_ = QString::fromStdString(err);
            refused_[d.path] = now;
            emit connectionChanged();
            continue;
        }
        QString why;
        if (attach(std::move(dev), d, &why)) return;
        refused_[d.path] = now;
        error_ = why;
        emit connectionChanged();
    }
}

void SpeedEditorControl::lost() {
    if (!device_) return;
    detach();
    state_->message(tr("The Blackmagic keyboard went away"), 4000);
}

bool SpeedEditorControl::attach(std::unique_ptr<HidDevice> device, const HidDeviceInfo& info, QString* error) {
    detach();
    ++generation_;
    device_ = std::move(device);
    product_ = info.product;
    std::string why;
    const int seconds = speed::authenticate([this](const std::vector<uint8_t>& r) { return device_->sendFeature(r); },
                                            [this](uint8_t id, std::vector<uint8_t>& r) { return device_->getFeature(id, r); }, &why);
    if (seconds <= 0) {
        device_.reset();
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    authTimer_->start(std::max(1, seconds - 30) * 1000);  // renewed half a minute early
    name_ = !info.name.empty() ? QString::fromStdString(info.name)
            : info.product == speed::kEditorKeyboard ? tr("DaVinci Resolve Editor Keyboard")
                                                     : tr("DaVinci Resolve Speed Editor");
    error_.clear();
    decoder_.reset();
    battery_ = -1;
    charging_ = false;
    accumulated_ = 0;
    shuttleSent_ = 0;
    wheelModeKnown_ = false;
    endTarget();
    holding_ = liveHeld_ = Key::None;
    rollClip_ = 0;
    ledsKnown_ = false;
    setJogMode(jogMode_);
    refreshLeds();
    ledTimer_->start();
    emit connectionChanged();
    return true;
}

void SpeedEditorControl::detach() {
    if (!device_) return;
    ledTimer_->stop();
    authTimer_->stop();
    deferTimer_->stop();
    deferred_ = Key::None;
    stopShuttle();
    endTarget();
    endEntry(false);
    holding_ = liveHeld_ = Key::None;
    device_.reset();
    ++generation_;
    name_.clear();
    battery_ = -1;
    emit connectionChanged();
}

bool SpeedEditorControl::renew() {
    if (!device_) return false;
    std::string why;
    const int seconds = speed::authenticate([this](const std::vector<uint8_t>& r) { return device_->sendFeature(r); },
                                            [this](uint8_t id, std::vector<uint8_t>& r) { return device_->getFeature(id, r); }, &why);
    if (seconds <= 0) {
        error_ = QString::fromStdString(why);
        return false;
    }
    authTimer_->start(std::max(1, seconds - 30) * 1000);
    return true;
}

void SpeedEditorControl::send(const std::vector<uint8_t>& report) {
    if (device_) device_->write(report);
}

void SpeedEditorControl::feed(const std::vector<uint8_t>& report) {
    if (!device_) return;
    // A dialog open (the keys' settings among them): keys and the wheel wait for it (a key let go still ends a hold).
    // (Shuttling can still be stopped by turning the wheel back.)
    const bool modal = QApplication::activeModalWidget() != nullptr;
    for (const speed::Event& e : decoder_.feed(report.data(), report.size())) {
        switch (e.kind) {
            case speed::Event::KeyDown:
                if (!modal) keyDown(e.key);
                break;
            case speed::Event::KeyUp: keyUp(e.key); break;
            case speed::Event::Jog:
                if (!modal || (jogMode_ == Key::Shuttle && shuttleSpeed(e.value) == 0)) jog(e.mode, e.value);
                break;
            case speed::Event::Battery:
                if (battery_ != e.level || charging_ != e.charging) {
                    battery_ = e.level;
                    charging_ = e.charging;
                    emit batteryChanged();
                }
                break;
            case speed::Event::None: break;
        }
    }
}

// ---- Keys

QString SpeedEditorControl::defaultBinding(Key k) {
    const Binding* b = bindingOf(k);
    return b ? QString::fromLatin1(b->what) : QString();
}

QString SpeedEditorControl::binding(Key k) const {
    const auto it = changes_.find(k);
    return it != changes_.end() ? it->second : defaultBinding(k);
}

QString SpeedEditorControl::secondBinding(Key k) const {
    const Binding* b = bindingOf(k);
    return b && binding(k) == defaultBinding(k) ? QString::fromLatin1(b->second) : QString();
}

void SpeedEditorControl::setBinding(Key k, const QString& what) {
    if (what == defaultBinding(k)) changes_.erase(k);
    else changes_[k] = what;
}

QJsonObject SpeedEditorControl::bindingChanges() const {
    QJsonObject out;
    for (const auto& [k, what] : changes_) out.insert(QString::fromStdString(speed::keyName(k)), what);
    return out;
}

void SpeedEditorControl::setBindingChanges(const QJsonObject& changes) {
    changes_.clear();
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        Key k;
        if (speed::keyFromName(it.key().toStdString(), k) && it.value().isString()) setBinding(k, it.value().toString());
    }
}

QStringList SpeedEditorControl::builtIns() {
    QStringList out;
    for (const auto& [id, label] : kBuiltIns) out << QString::fromLatin1(id);
    return out;
}

QString SpeedEditorControl::builtInLabel(const QString& id) {
    for (const auto& [i, label] : kBuiltIns)
        if (id == QLatin1String(i)) return tr(label);
    return id;
}

void SpeedEditorControl::keyDown(Key k) {
    // TRANS waiting while another key comes: it goes first, as pressed.
    if (deferred_ != Key::None && deferred_ != k) {
        deferTimer_->stop();
        const Key waiting = std::exchange(deferred_, Key::None);
        run(binding(waiting), waiting);
    }
    // LIVE O/WR latches when let go, unless a CAM key pressed while it was down picked a bank.
    if (binding(k) == QLatin1String("speed:live_overwrite")) {
        liveHeld_ = k;
        bankPicked_ = false;
        return;
    }
    if (liveHeld_ != Key::None && binding(k).startsWith(QLatin1String("speed:cam"))) {
        bankPicked_ = true;
        const int bank = binding(k).mid(9).toInt() - 1;
        if (!hooks_.setBank || !hooks_.setBank(bank)) state_->message(tr("No bank %1 of angles here").arg(bank + 1), 3000);
        refreshLeds();
        return;
    }
    const QString second = secondBinding(k);
    if (k == lastKey_ && lastPress_.isValid() && lastPress_.elapsed() < kDoublePressMs && !second.isEmpty()) {
        // Pressed twice: what the brackets say (a primary still waiting is dropped).
        lastKey_ = Key::None;
        if (deferred_ == k) {
            deferTimer_->stop();
            deferred_ = Key::None;
        }
        if (holding_ == k) {
            holding_ = Key::None;
            endTarget();
        }
        second_ = true;
        run(second, k);
        second_ = false;
        return;
    }
    lastKey_ = k;
    lastPress_.restart();
    // TRANS waits to see whether it is pressed again (else a title would come with a transition).
    if (k == Key::Transition && !second.isEmpty()) {
        deferred_ = k;
        deferTimer_->start();
        return;
    }
    run(binding(k), k);
}

void SpeedEditorControl::keyUp(Key k) {
    if (k == liveHeld_) {
        liveHeld_ = Key::None;
        if (!bankPicked_) run(binding(k), k);
        return;
    }
    if (holding_ != k) return;
    holding_ = Key::None;
    if (target_ == Target::Level || target_ == Target::TransitionDuration) endTarget();
    refreshLeds();
}

void SpeedEditorControl::run(const QString& what, Key k) {
    if (what.isEmpty()) return;
    if (what.startsWith(QLatin1String("speed:"))) {
        runBuiltIn(what, k);
    } else if (QAction* a = keymap::find(window_, what); !a) {
        state_->message(tr("No command %1").arg(what), 4000);
    } else if (!a->isEnabled()) {
        state_->message(tr("%1 is not available now").arg(a->text().remove(QLatin1Char('&'))), 4000);
    } else {
        a->trigger();
    }
    refreshLeds();  // what it changed shows at once
}

void SpeedEditorControl::runBuiltIn(const QString& id, Key k) {
    PlaybackController* c = hooks_.controller ? hooks_.controller() : nullptr;
    const QString name = id.mid(6);
    if (name == QLatin1String("jog")) return setJogMode(Key::Jog);
    if (name == QLatin1String("shuttle")) return setJogMode(Key::Shuttle);
    if (name == QLatin1String("scroll")) return setJogMode(Key::Scroll);
    if (name == QLatin1String("source") || name == QLatin1String("timeline")) {
        stopShuttle();  // (it would run on in the monitor left)
        if (hooks_.showMonitor) hooks_.showMonitor(name == QLatin1String("source"));
        return;
    }
    if (name == QLatin1String("play")) {
        if (shuttleSent_ != 0 && shuttled_ && shuttled_->isPlaying()) {
            stopShuttle();
        } else {
            shuttleSent_ = 0;
            shuttled_ = nullptr;
            if (c) c->togglePlay();
        }
        return;
    }
    if (name == QLatin1String("timecode")) {
        if (entering_) endEntry(false);  // (pressed again: put away)
        else startEntry();
        return;
    }
    if (name == QLatin1String("double_zero")) {
        if (!entering_) startEntry();
        typeEntry(QStringLiteral("00"));
        return;
    }
    if (name == QLatin1String("enter")) {
        if (entering_) endEntry(true);
        return;
    }
    if (name == QLatin1String("frames_timecode")) {
        const bool feet = counterDisplay() == Counter::Timecode;
        if (QAction* a = window_->findChild<QAction*>(feet ? QStringLiteral("counterFeet") : QStringLiteral("counterTimecode"))) a->trigger();
        else setCounterDisplay(feet ? Counter::Feet : Counter::Timecode);
        state_->message(feet ? tr("Readouts in feet and frames") : tr("Readouts in timecode"), 3000);
        return;
    }
    if (name.startsWith(QLatin1String("sort_"))) {
        const QString field = name == QLatin1String("sort_camera") ? QStringLiteral("camera")
                              : name == QLatin1String("sort_date") ? QStringLiteral("created")
                                                                   : QStringLiteral("name");
        if (!hooks_.sortBin || !hooks_.sortBin(field)) state_->message(tr("The media bin cannot be put in that order"), 3000);
        return;
    }
    if (name.startsWith(QLatin1String("cam"))) {
        const int angle = name.mid(3).toInt() - 1;
        if (hooks_.switchAngle && !hooks_.switchAngle(angle, liveOverwrite_)) state_->message(tr("No angle on that key at the playhead"), 3000);
        refreshLeds();
        return;
    }
    if (name == QLatin1String("live_overwrite")) {
        liveOverwrite_ = !liveOverwrite_;
        state_->message(liveOverwrite_ ? tr("Live overwrite: angles cut at the playhead") : tr("Live overwrite off"), 3000);
        refreshLeds();
        return;
    }
    if (name == QLatin1String("cut")) return void(setEditTransition(""));
    if (name == QLatin1String("dissolve")) return void(setEditTransition("cross_dissolve"));
    if (name == QLatin1String("smooth_cut")) return void(setEditTransition("smooth_cut"));
    if (name == QLatin1String("audio_level") || name == QLatin1String("transition_duration")) {
        startGesture();
        target_ = name == QLatin1String("audio_level") ? Target::Level : Target::TransitionDuration;
        holding_ = k;
        return;
    }
    if (name == QLatin1String("escape")) {
        endTarget();
        if (QAction* a = keymap::find(window_, QStringLiteral("Sequence/End Trim Mode"))) a->trigger();
        return;
    }
    const Sequence* s = state_->sequence();
    if (!s) return;
    if (name == QLatin1String("trim_in") || name == QLatin1String("trim_out") || name == QLatin1String("roll")) {
        endTarget();
        stopShuttle();
        accumulated_ = 0;
        // The clip under the playhead before it moves to the edit: ROLL pressed again slides that one.
        rollClip_ = 0;
        if (const Clip* under = edit::clipAt(*s, {TrackKind::Video, state_->targetVideoTrack()}, state_->playhead())) rollClip_ = under->id;
        if (hooks_.selectEdit) hooks_.selectEdit(name == QLatin1String("roll") ? 0 : name == QLatin1String("trim_out") ? 1 : 2);
        stopShuttle();
        wheelModeKnown_ = false;  // (in SHTL the wheel's middle is where it is now: it trims from standing)
        return;
    }
    if (name == QLatin1String("slip_source") || name == QLatin1String("slip_dest") || name == QLatin1String("slide")) {
        Id outgoing = 0, incoming = 0;
        FrameTime at = 0;
        Id clip = 0;
        if (name == QLatin1String("slide")) {
            if (second_ && k == Key::Roll && rollClip_ && edit::clipById(*s, rollClip_)) clip = rollClip_;
            else if (const Clip* under = edit::clipAt(*s, {TrackKind::Video, state_->targetVideoTrack()}, state_->playhead())) clip = under->id;
            rollClip_ = 0;
        } else if (targetEdit(outgoing, incoming, at)) {
            clip = name == QLatin1String("slip_source") ? incoming : outgoing;
        }
        if (!clip) return state_->message(tr("No clip there on the target video track"), 3000);
        if (QAction* a = keymap::find(window_, QStringLiteral("Sequence/End Trim Mode")); a && hooks_.trimming && hooks_.trimming()) a->trigger();
        startGesture();
        target_ = name == QLatin1String("slide") ? Target::Slide : Target::Slip;
        targetClip_ = clip;
        const Clip* cl = edit::clipById(*s, clip);
        state_->message((target_ == Target::Slide ? tr("Sliding %1: turn the wheel (ESC ends)") : tr("Slipping %1: turn the wheel (ESC ends)"))
                            .arg(cl ? QString::fromStdString(cl->name) : QString()),
                        4000);
        return;
    }
}

// ---- The wheel

void SpeedEditorControl::setJogMode(Key mode) {
    if (mode != Key::Jog && mode != Key::Shuttle && mode != Key::Scroll) return;
    if (mode != jogMode_) stopShuttle();  // leaving the shuttle stops it
    jogMode_ = mode;
    accumulated_ = 0;
    wheelModeKnown_ = false;
    refreshLeds();  // (the device's wheel mode with them)
}

double SpeedEditorControl::shuttleSpeed(int32_t position) {
    // Eight zones each way over the half turn, a sixteenth of a turn each: a quarter speed up to 32 times.
    const int v = std::min(std::abs(position), speed::kJogHalfTurn);
    if (v < 64) return 0;
    static const double speeds[] = {0.25, 0.5, 1, 2, 4, 8, 16, 32};
    const int zone = std::min(7, v * 8 / (speed::kJogHalfTurn + 1));
    return position < 0 ? -speeds[zone] : speeds[zone];
}

void SpeedEditorControl::jog(speed::JogMode mode, int32_t value) {
    const bool absolute = mode == speed::JogMode::Absolute || mode == speed::JogMode::AbsoluteDeadZero;
    // Slipping, sliding, a level, a transition or a trim take the wheel's turns in SHTL too (the device turned
    // relative for them).
    if (jogMode_ == Key::Shuttle && !wheelTurns()) {
        if (!absolute) return;  // (the mode is still changing)
        const double v = shuttleSpeed(value);
        // In Trim mode the shuttle trims the edit as it plays, at its speed; back to the middle keeps the trim.
        if (hooks_.trimming && hooks_.trimming() && hooks_.shuttleTrim) {
            if (v == trimShuttleSent_) return;
            trimShuttleSent_ = v;
            hooks_.shuttleTrim(v);
            return;
        }
        if (v == shuttleSent_) return;
        PlaybackController* c = shuttleSent_ != 0 && shuttled_ ? shuttled_.data() : hooks_.controller ? hooks_.controller() : nullptr;
        shuttleSent_ = v;
        shuttled_ = v != 0 ? c : nullptr;
        if (c) c->setSpeed(v);
        return;
    }
    if (absolute) return;
    accumulated_ += value;
    const int steps = accumulated_ / speed::kJogStep;
    accumulated_ -= steps * speed::kJogStep;
    if (steps) turn(steps);
}

void SpeedEditorControl::turn(int steps) {
    const Sequence* s = state_->sequence();
    PlaybackController* c = hooks_.controller ? hooks_.controller() : nullptr;
    const double fps = s && s->fpsValue() > 0 ? s->fpsValue() : 25.0;
    const FrameTime frames = jogMode_ == Key::Scroll ? FrameTime(steps) * std::max<FrameTime>(1, FrameTime(std::lround(fps / 4))) : steps;
    const QString key = group_;
    switch (target_) {
        case Target::Slip:
        case Target::Slide: {
            const Id clip = targetClip_;
            const bool slide = target_ == Target::Slide;
            QString why;
            const bool ok = state_->edit(
                slide ? tr("Slide") : tr("Slip"),
                [&](Project& p, Sequence& sq) {
                    const edit::Result r = slide ? edit::slide(p, sq, clip, frames) : edit::slip(p, sq, clip, frames);
                    why = QString::fromStdString(r.error);
                    return r.ok;
                },
                key);
            if (!ok && !why.isEmpty()) state_->message(why, 3000);
            return;
        }
        case Target::Level: {
            if (!s) return;
            // The selected sound clips, else the sound at the playhead on the target audio track (and its links).
            std::vector<Id> ids;
            for (Id id : state_->selectedClips())
                for (Id l : edit::linkedClips(*s, id))
                    if (auto loc = edit::locate(*s, l); loc && loc->track.kind == TrackKind::Audio && std::find(ids.begin(), ids.end(), l) == ids.end())
                        ids.push_back(l);
            if (ids.empty())
                if (const Clip* under = edit::clipAt(*s, {TrackKind::Audio, state_->targetAudioTrack()}, state_->playhead()))
                    for (Id l : edit::linkedClips(*s, under->id))
                        if (auto loc = edit::locate(*s, l); loc && loc->track.kind == TrackKind::Audio) ids.push_back(l);
            if (ids.empty()) return state_->message(tr("No sound at the playhead on the target audio track"), 3000);
            const FrameTime at = state_->playhead();
            double level = 0;
            state_->edit(
                tr("Audio Level"),
                [&](Project& p, Sequence& sq) {
                    for (Id id : ids) {
                        Clip* cl = edit::clipById(sq, id);
                        if (!cl) continue;
                        if (cl->audio.empty()) cl->audio = makeEffect(p, "volume");
                        Param& g = cl->audio.params["gain_db"];
                        const FrameTime t = std::clamp<FrameTime>(at - cl->start, 0, std::max<FrameTime>(0, cl->duration - 1));
                        level = std::clamp(g.at(t) + kLevelStep * steps, -60.0, 24.0);
                        g.set(t, level);
                    }
                    return true;
                },
                key);
            state_->message(tr("Audio level %1 dB").arg(level, 0, 'f', 1), 2000);
            return;
        }
        case Target::TransitionDuration: {
            Id outgoing = 0, incoming = 0;
            FrameTime at = 0;
            if (!s || !targetEdit(outgoing, incoming, at)) return;
            const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()});
            const Transition* tr0 = nullptr;
            for (const Transition& tr : t->transitions)
                if (tr.clipA == outgoing && tr.clipB == incoming) tr0 = &tr;
            if (!tr0) return state_->message(tr("No transition at the edit"), 3000);
            const Id id = tr0->id;
            const FrameTime want = std::max<FrameTime>(2, tr0->duration + frames);
            FrameTime set = want;
            state_->edit(
                tr("Transition Duration"),
                [&](Project&, Sequence& sq) {
                    const edit::Result r = edit::setTransitionDuration(sq, id, want);
                    if (r.ok && r.applied > 0) set = r.applied;
                    return r.ok;
                },
                key);
            state_->message(tr("Transition %1 frames").arg(set), 2000);
            return;
        }
        case Target::None: break;
    }
    if (hooks_.trimming && hooks_.trimming()) {
        if (hooks_.trimBy) hooks_.trimBy(frames);
        return;
    }
    if (c) c->step(int(frames));
}

void SpeedEditorControl::startGesture() {
    endTarget();
    stopShuttle();
    ++gesture_;
    accumulated_ = 0;
    // Its edits one undo step however slowly the wheel turns (unless a script's run is grouping already).
    group_ = QStringLiteral("speed-editor:%1").arg(gesture_);
    if (state_->undoGroup().isEmpty()) state_->setUndoGroup(group_);
}

void SpeedEditorControl::endTarget() {
    target_ = Target::None;
    targetClip_ = 0;
    rollClip_ = 0;
    if (!group_.isEmpty() && state_->undoGroup() == group_) state_->setUndoGroup({});
    group_.clear();
}

bool SpeedEditorControl::wheelTurns() const {
    // (in SHTL a trim takes the shuttle's speed rather than the wheel's turns, where the window can trim so)
    return target_ != Target::None || (hooks_.trimming && hooks_.trimming() && !(jogMode_ == Key::Shuttle && hooks_.shuttleTrim));
}

void SpeedEditorControl::syncWheelMode() {
    // Back to the shuttle, the device's zero is where the wheel is then (so it does not start playing at once).
    const speed::JogMode m = jogMode_ == Key::Shuttle && !wheelTurns() ? speed::JogMode::AbsoluteDeadZero : speed::JogMode::Relative2;
    if (wheelModeKnown_ && m == wheelModeSent_) return;
    if (m != speed::JogMode::AbsoluteDeadZero) stopShuttle();
    send(speed::jogModeReport(m));
    wheelModeSent_ = m;
    wheelModeKnown_ = true;
    accumulated_ = 0;
}

void SpeedEditorControl::stopShuttle() {
    if (trimShuttleSent_ != 0 && hooks_.shuttleTrim) hooks_.shuttleTrim(0);
    trimShuttleSent_ = 0;
    if (shuttleSent_ != 0)
        if (PlaybackController* c = shuttled_ ? shuttled_.data() : hooks_.controller ? hooks_.controller() : nullptr) c->setSpeed(0);
    shuttleSent_ = 0;
    shuttled_ = nullptr;
}

// ---- The edit nearest the playhead

bool SpeedEditorControl::targetEdit(Id& outgoing, Id& incoming, FrameTime& at) const {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()});
    if (!t) return false;
    const FrameTime here = state_->playhead();
    FrameTime best = -1;
    for (const Clip& c : t->clips)
        for (FrameTime f : {c.start, c.end()})
            if (best < 0 || std::llabs(f - here) < std::llabs(best - here)) best = f;
    if (best < 0) return false;
    outgoing = incoming = 0;
    for (const Clip& c : t->clips) {
        if (c.end() == best) outgoing = c.id;
        if (c.start == best) incoming = c.id;
    }
    at = best;
    return true;
}

std::string SpeedEditorControl::editTransition() const {
    Id outgoing = 0, incoming = 0;
    FrameTime at = 0;
    if (!targetEdit(outgoing, incoming, at)) return "?";
    const Track* t = trackAt(*state_->sequence(), {TrackKind::Video, state_->targetVideoTrack()});
    for (const Transition& tr : t->transitions)
        if (tr.clipA == outgoing && tr.clipB == incoming) return tr.type;
    return "";
}

bool SpeedEditorControl::setEditTransition(const std::string& type) {
    Id outgoing = 0, incoming = 0;
    FrameTime at = 0;
    const Sequence* s = state_->sequence();
    if (!s || !targetEdit(outgoing, incoming, at)) {
        state_->message(tr("No edit on the target video track"), 3000);
        return false;
    }
    const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()});
    const Transition* existing = nullptr;
    for (const Transition& tr : t->transitions)
        if (tr.clipA == outgoing && tr.clipB == incoming) existing = &tr;
    if (type.empty()) {
        if (!existing) return true;  // a cut already
        const Id id = existing->id;
        return state_->apply(tr("Cut"), [id](Project&, Sequence& sq) { return edit::removeTransition(sq, id); });
    }
    if (existing && existing->type == type) return true;
    const double fps = s->fpsValue() > 0 ? s->fpsValue() : 25.0;
    // The length it had, else a second for a dissolve and a sixth of one for a smooth cut (it bridges a jump cut).
    const FrameTime duration = existing ? existing->duration
                               : type == "smooth_cut" ? std::max<FrameTime>(2, FrameTime(std::lround(fps / 6)))
                                                      : FrameTime(std::lround(fps));
    const Id clip = incoming ? incoming : outgoing;
    const edit::Edge edge = incoming ? edit::Edge::In : edit::Edge::Out;
    const bool ok = state_->apply(type == "smooth_cut" ? tr("Smooth Cut") : tr("Dissolve"), [=](Project& p, Sequence& sq) {
        return edit::addTransition(p, sq, clip, edge, type, duration);
    });
    refreshLeds();
    return ok;
}

// ---- Timecode entry

bool SpeedEditorControl::readTimecodeEntry(const QString& entry, Rational fps, FrameTime& frames, bool& relative) {
    QString digits = entry.trimmed();
    relative = digits.startsWith('+') || digits.startsWith('-');
    const bool back = digits.startsWith('-');
    if (relative) digits = digits.mid(1);
    if (digits.isEmpty() || digits.size() > 8 || std::any_of(digits.begin(), digits.end(), [](QChar c) { return !c.isDigit(); })) return false;
    // Filled from the right: frames, then seconds, minutes and hours, two digits each.
    digits = digits.rightJustified(8, '0');
    const QString text = digits.mid(0, 2) + ':' + digits.mid(2, 2) + ':' + digits.mid(4, 2) + (isDropFrameRate(fps) ? ';' : ':') + digits.mid(6, 2);
    FrameTime t = 0;
    if (!parseTimecode(text.toStdString(), fps, t)) return false;
    frames = back ? -t : t;
    return true;
}

void SpeedEditorControl::startEntry() {
    if (entering_) return;
    entering_ = true;
    entry_.clear();
    qApp->installEventFilter(this);  // (the digits come from the keyboard's own keys)
    showEntry();
}

void SpeedEditorControl::typeEntry(const QString& text) {
    for (const QChar c : text) {
        if ((c == '+' || c == '-') && entry_.isEmpty()) entry_ += c;
        else if (c.isDigit() && entry_.size() < 9) entry_ += c;
    }
    showEntry();
}

void SpeedEditorControl::showEntry() {
    const Sequence* s = state_->sequence();
    FrameTime t = 0;
    bool relative = false;
    const Rational fps = s ? s->fps : Rational{30, 1};
    const QString shown = readTimecodeEntry(entry_.isEmpty() ? QStringLiteral("0") : entry_, fps, t, relative)
                              ? (relative ? QString(entry_.front()) : QString()) + QString::fromStdString(formatTimecode(std::llabs(t), fps))
                              : entry_;
    state_->message(relative ? tr("Move by %1 (DUR ENTER)").arg(shown) : tr("Go to %1 (DUR ENTER)").arg(shown), 10000);
}

void SpeedEditorControl::endEntry(bool go) {
    if (!entering_) return;
    entering_ = false;
    qApp->removeEventFilter(this);
    const QString typed = std::exchange(entry_, QString());
    if (!go) {
        if (device_) state_->message(tr("Timecode entry put away"), 2000);
        return;
    }
    const Sequence* s = state_->sequence();
    FrameTime t = 0;
    bool relative = false;
    if (!s || !readTimecodeEntry(typed, s->fps, t, relative)) {
        if (!typed.isEmpty()) state_->message(tr("Not a timecode: %1").arg(typed), 3000);
        return;
    }
    // In Trim mode a length trims the edit by it.
    if (relative && hooks_.trimming && hooks_.trimming() && hooks_.trimBy) {
        if (hooks_.trimBy(t)) state_->message(tr("Trimmed %1 frame(s)").arg(t), 3000);
        return;
    }
    PlaybackController* c = hooks_.controller ? hooks_.controller() : nullptr;
    if (!c) return;
    stopShuttle();
    const FrameTime to = std::max<FrameTime>(0, relative ? c->position() + t : t);
    c->pause();
    c->seek(to);
    state_->message(tr("At %1").arg(QString::fromStdString(formatTimecode(to, s->fps))), 3000);
}

bool SpeedEditorControl::eventFilter(QObject* watched, QEvent* event) {
    if (!entering_ || (event->type() != QEvent::KeyPress && event->type() != QEvent::ShortcutOverride)) return QObject::eventFilter(watched, event);
    auto* k = static_cast<QKeyEvent*>(event);
    const int key = k->key();
    const bool digit = key >= Qt::Key_0 && key <= Qt::Key_9;
    const bool ours = digit || key == Qt::Key_Plus || key == Qt::Key_Minus || key == Qt::Key_Backspace || key == Qt::Key_Return ||
                      key == Qt::Key_Enter || key == Qt::Key_Escape;
    if (!ours || (k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) return QObject::eventFilter(watched, event);
    // The keys are the entry's while it is under way (a digit's shortcut, a multicam angle's, does not run).
    event->accept();
    if (event->type() == QEvent::ShortcutOverride) return true;
    if (digit) typeEntry(QString(QChar('0' + (key - Qt::Key_0))));
    else if (key == Qt::Key_Plus) typeEntry(QStringLiteral("+"));
    else if (key == Qt::Key_Minus) typeEntry(QStringLiteral("-"));
    else if (key == Qt::Key_Backspace) entry_.chop(1), showEntry();
    else endEntry(key != Qt::Key_Escape);
    return true;
}

// ---- Lights

void SpeedEditorControl::refreshLeds() {
    if (!device_) return;
    syncWheelMode();
    uint32_t leds = 0;
    for (Key k : speed::allKeys()) {
        const uint32_t bit = speed::ledBit(k);
        if (!bit) continue;
        const QString what = binding(k);
        bool on = false;
        if (what.startsWith(QLatin1String("speed:cam"))) {
            on = hooks_.angle && hooks_.angle() == (hooks_.bank ? hooks_.bank() : 0) * 9 + what.mid(9).toInt() - 1;
        } else if (what == QLatin1String("speed:live_overwrite")) {
            on = liveOverwrite_;
        } else if (what == QLatin1String("speed:cut") || what == QLatin1String("speed:dissolve") || what == QLatin1String("speed:smooth_cut")) {
            const std::string type = editTransition();
            on = what == QLatin1String("speed:cut")        ? type.empty()
                 : what == QLatin1String("speed:dissolve") ? type == "cross_dissolve"
                                                           : type == "smooth_cut";
        } else if (!what.startsWith(QLatin1String("speed:")) && !what.isEmpty()) {
            const QAction* a = keymap::find(window_, what);
            on = a && a->isCheckable() && a->isChecked();
        }
        if (on) leds |= bit;
    }
    const uint8_t jogLeds = speed::jogLedBit(jogMode_);
    if (product_ == speed::kEditorKeyboard) leds = 0;  // (its keys have no lights)
    else if (!ledsKnown_ || leds != ledsSent_) send(speed::ledReport(leds));
    if (!ledsKnown_ || jogLeds != jogLedsSent_) send(speed::jogLedReport(jogLeds));
    ledsSent_ = leds;
    jogLedsSent_ = jogLeds;
    ledsKnown_ = true;
}

}  // namespace montage
