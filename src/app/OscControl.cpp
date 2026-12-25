#include "OscControl.h"

#include <QAction>
#include <QDateTime>
#include <QDial>
#include <QElapsedTimer>
#include <QPointer>
#include <QRandomGenerator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkDatagram>
#include <QRegularExpression>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QUdpSocket>
#include <algorithm>
#include <ctime>
#include <cmath>

#include "EditorState.h"
#include "Keymap.h"
#include "LiveLink.h"
#include "MixerPanel.h"
#include "PlaybackController.h"
#include "SurroundPanner.h"
#include "control/AdmOsc.h"
#include "core/History.h"

namespace montage {

namespace {

QByteArray compact(const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

// The same text, in a time that does not tell how much of it matched.
bool sameKey(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (qsizetype i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

// How long a sender on another computer may be quiet and still be let in: longer than from Friday evening to Tuesday
// morning (87 hours), as a panel used every working day is over a long weekend. A panel let go does nothing until
// it sends the key, and with no feedback port it cannot be told why, so this is on its side. The price: a router can
// give the address of a computer that has gone to another after a day, and that one is then let in for what is left.
constexpr qint64 kQuietMs = qint64(96) * 3600 * 1000;
// So many computers let in at a time (a room's panels, tablets and desks many times over): beyond it the longest quiet
// is let go.
constexpr size_t kMaxAdmitted = 64;
// How often one let go is told so, however much it sends.
constexpr qint64 kTellEveryMs = 60 * 1000;
// Errors sent to other computers in a second: more than anyone reads or a button panel's worst moment makes. A message
// can be a few bytes and its error a hundred, so one for every message would make Montage send many times what it is
// sent, to whichever let-in computer's address was written on it.
constexpr int kMaxErrorsASecond = 20;

}  // namespace

OscControl::OscControl(EditorState* state, MixerPanel* mixer, PlaybackController* program, LiveLink* link, QWidget* window,
                       QObject* parent)
    : QObject(parent), state_(state), mixer_(mixer), program_(program), link_(link), window_(window) {
    feedbackTimer_ = new QTimer(this);
    feedbackTimer_->setInterval(100);
    connect(feedbackTimer_, &QTimer::timeout, this, &OscControl::sendFeedback);
}

OscControl::~OscControl() = default;

bool OscControl::start(quint16 port, bool network, QString* error) {
    stop();
    if (network && key_.isEmpty()) {
        if (error) *error = tr("OSC from other computers needs a key");
        return false;
    }
    admitted_.clear();
    if (!peer_.isLoopback()) peer_.clear();  // (let in again before it is sent anything)
    auto* socket = new QUdpSocket(this);
    if (!socket->bind(network ? QHostAddress(QHostAddress::Any) : QHostAddress(QHostAddress::LocalHost), port)) {
        if (error) *error = tr("Cannot listen for OSC on port %1: %2").arg(port).arg(socket->errorString());
        delete socket;
        return false;
    }
    socket_ = socket;
    connect(socket_, &QUdpSocket::readyRead, this, &OscControl::readPending);
    playingSent_ = loopSent_ = -1;
    timecodeSent_.clear();
    feedbackTimer_->start();
    emit runningChanged(true);
    return true;
}

void OscControl::stop() {
    if (!socket_) return;
    feedbackTimer_->stop();
    socket_->close();
    socket_->deleteLater();
    socket_ = nullptr;
    emit runningChanged(false);
}

void OscControl::setKey(const QString& key) {
    if (key != key_) {
        admitted_.clear();
        if (!peer_.isLoopback()) peer_.clear();
    }
    key_ = key;
}

QString OscControl::makeKey() {
    QByteArray bytes(24, Qt::Uninitialized);
    QRandomGenerator::system()->generate(bytes.begin(), bytes.end());
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

bool OscControl::isRunning() const { return socket_ != nullptr; }
quint16 OscControl::port() const { return socket_ ? socket_->localPort() : 0; }

QHostAddress OscControl::plainAddress(const QHostAddress& a) {
    bool ok = false;
    const quint32 v4 = a.toIPv4Address(&ok);
    return ok && a.protocol() == QAbstractSocket::IPv6Protocol ? QHostAddress(v4) : a;
}

void OscControl::readPending() {
    // A few hundred at a time, then back to the event loop (a flood cannot hold the window).
    for (int n = 0; n < 256 && socket_ && socket_->hasPendingDatagrams(); ++n) {
        const QNetworkDatagram d = socket_->receiveDatagram();
        const QHostAddress from = plainAddress(d.senderAddress());
        // (Its own datagrams, should a feedback port point back at it, are not read as messages.)
        if (d.senderPort() == socket_->localPort() && (from.isLoopback() || from == plainAddress(socket_->localAddress()))) continue;
        std::vector<osc::Message> messages;
        std::string err;
        const QByteArray data = d.data();
        if (!osc::parse(std::string(data.constData(), size_t(data.size())), messages, &err)) {
            // (answered, not taken as the feedback peer; one not let in is not answered)
            if (from.isLoopback() || letIn(from)) sendError(QString::fromStdString(err), from);
            continue;
        }
        for (const osc::Message& m : messages) handle(m, from);
    }
    if (socket_ && socket_->hasPendingDatagrams()) QTimer::singleShot(0, this, &OscControl::readPending);
}

void OscControl::setFeedbackPort(quint16 port) {
    if (port != feedbackPort_) playingSent_ = loopSent_ = -1, timecodeSent_.clear();  // (everything again to the new port)
    feedbackPort_ = port;
}

void OscControl::send(const osc::Message& m) { send(m, peer_); }

void OscControl::send(const osc::Message& m, const QHostAddress& to) {
    if (!socket_ || !feedbackPort_ || to.isNull()) return;
    if (feedbackPort_ == socket_->localPort() && (to.isLoopback() || to == socket_->localAddress())) return;  // (not to itself)
    const std::string bytes = osc::encode(m);
    socket_->writeDatagram(bytes.data(), qint64(bytes.size()), to, feedbackPort_);
}

void OscControl::sendError(const QString& why, const QHostAddress& to) {
    if (!to.isLoopback()) {
        if (const qint64 t = now(); t - errorsMs_ >= 1000 || t < errorsMs_) errorsMs_ = t, errors_ = 0;
        if (++errors_ > kMaxErrorsASecond) return;
    }
    send({"/montage/error", {osc::string(why.toStdString())}}, to);
}

qint64 OscControl::now() const { return clock_ ? clock_() : uptimeMs(); }

qint64 OscControl::uptimeMs() {
#if defined(__linux__) || defined(__APPLE__)
#ifdef __linux__
    constexpr clockid_t id = CLOCK_BOOTTIME;
#else
    constexpr clockid_t id = CLOCK_MONOTONIC_RAW;
#endif
    timespec at{};
    if (::clock_gettime(id, &at) == 0) return qint64(at.tv_sec) * 1000 + at.tv_nsec / 1000000;
#endif
    QElapsedTimer t;  // (Windows' counts sleep as it is)
    t.start();
    return t.msecsSinceReference();
}

void OscControl::letGo() {
    const qint64 t = now();
    for (Admitted& a : admitted_)
        if (!a.lapsed && t - a.heardMs > kQuietMs) {
            a.lapsed = true;
            a.toldMs = t - kTellEveryMs;
            if (peer_ == a.from) peer_.clear();  // (no feedback to it either)
        }
}

OscControl::Admitted* OscControl::letIn(const QHostAddress& from) {
    letGo();
    const auto it = std::find_if(admitted_.begin(), admitted_.end(), [&](const Admitted& a) { return a.from == from; });
    return it == admitted_.end() || it->lapsed ? nullptr : &*it;
}

void OscControl::hold(QAbstractSlider* control) {
    if (!control) return;
    control->setSliderDown(true);
    heldUntil_[control] = QDateTime::currentMSecsSinceEpoch() + 1000;
    QPointer<QAbstractSlider> guard(control);
    QTimer::singleShot(1050, this, [this, guard, control] {
        const auto it = heldUntil_.find(control);
        if (it == heldUntil_.end() || QDateTime::currentMSecsSinceEpoch() < it->second) return;  // (moved again since)
        heldUntil_.erase(it);
        if (guard && guard->isSliderDown()) guard->setSliderDown(false);
    });
}

void OscControl::sendFeedback() {
    letGo();
    if (!feedbackPort_ || peer_.isNull()) return;
    const int playing = program_->isPlaying() ? 1 : 0, loop = program_->loop() ? 1 : 0;
    if (playing != playingSent_) send({"/montage/state/playing", {osc::int32(playingSent_ = playing)}});
    if (loop != loopSent_) send({"/montage/state/loop", {osc::int32(loopSent_ = loop)}});
    const Sequence* s = state_->sequence();
    const QString tc = s ? QString::fromStdString(formatTimecode(state_->playhead(), s->fps)) : QString();
    if (tc != timecodeSent_) send({"/montage/state/timecode", {osc::string((timecodeSent_ = tc).toStdString())}});
}

QString OscControl::slug(const QString& commandId) {
    QString out;
    for (const QString& part : commandId.split(QLatin1Char('/'))) {
        QString p = part.toLower();
        p.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("_"));
        p.remove(QRegularExpression(QStringLiteral("^_+|_+$")));
        if (!out.isEmpty()) out += QLatin1Char('/');
        out += p;
    }
    return out;
}

QList<std::pair<QString, QString>> OscControl::commandAddresses() const {
    QList<std::pair<QString, QString>> out;
    for (QAction* a : keymap::actions(window_)) {
        const QString id = keymap::idOf(a);
        if (!id.isEmpty()) out.push_back({QStringLiteral("/montage/command/") + slug(id), id});
    }
    return out;
}

bool OscControl::command(const QString& name, QString* error) {
    const auto it = commands_.find(name);
    if (it == commands_.end() || !it->second) {
        if (error) *error = tr("%1 is not available").arg(name);
        return false;
    }
    it->second();
    return true;
}

bool OscControl::runTool(const QString& name, const osc::Message& m, QString* error) {
    // Off unless allowed: any program that can send to the port could otherwise run them.
    if (!toolsAllowed_) {
        if (error) *error = tr("agent tools over OSC are off (Edit › Control Surface… › OSC › Allow agent tools)");
        return false;
    }
    if (name == QLatin1String("undo") || name == QLatin1String("montage_undo")) {
        if (error) *error = tr("use /montage/undo");
        return false;
    }
    QJsonObject args;
    if (!m.args.empty()) {
        const QByteArray json = QByteArray::fromStdString(m.args.front().text());
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
        if (!doc.isObject()) {
            if (error) *error = tr("a tool's argument is a JSON object, like {\"text\": \"Hi\"}");
            return false;
        }
        args = doc.object();
        // On the open project only (a "project" argument would edit another file, outside undo).
        if (args.contains("project")) {
            if (error) *error = tr("over OSC, tools work on the open project: leave out \"project\"");
            return false;
        }
    }
    const QString tool = name.startsWith(QLatin1String("montage_")) ? name : QStringLiteral("montage_") + name;
    const QJsonObject msg{{"jsonrpc", "2.0"}, {"id", ++calls_}, {"method", "tools/call"}, {"params", QJsonObject{{"name", tool}, {"arguments", args}}}};
    // One undo step for the call, its answer sent back to whoever asked when it comes (the window stays free meanwhile).
    const QString reply = QStringLiteral("/montage/reply/") + name;
    const QHostAddress asker = peer_;
    QPointer<OscControl> self(this);
    link_->handleScript(compact(msg), [self, reply, asker](QByteArray answer) {
        if (!self) return;
        const QJsonObject r = QJsonDocument::fromJson(answer).object();
        QString text;
        if (r.contains("error")) {
            text = r.value("error").toObject().value("message").toString();
            self->send({"/montage/error", {osc::string(text.toStdString())}}, asker);
            return;
        }
        const QJsonObject result = r.value("result").toObject();
        for (const QJsonValue& c : result.value("content").toArray()) text += c.toObject().value("text").toString();
        self->send({result.value("isError").toBool() ? std::string("/montage/error") : reply.toStdString(), {osc::string(text.toStdString())}}, asker);
    }, tr("OSC: %1").arg(name), QStringLiteral("osc-%1").arg(calls_));
    return true;
}

bool OscControl::adm(const osc::Message& m, QString* error) {
    std::string why;
    admosc::Change c;
    if (!admosc::parse(m, c, &why)) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    if (!c.object) return true;  // (an ADM-OSC message Montage has no use for)
    // Object n: the sequence's n-th audio track made an object.
    const Sequence* seq = state_->sequence();
    int track = -1;
    for (int i = 0, n = 0; seq && i < int(seq->audioTracks.size()); ++i)
        if (seq->audioTracks[size_t(i)].surround.object && ++n == c.object) track = i;
    if (track < 0) {
        if (error) *error = tr("No audio object %1 (a track is made one in its panner's menu)").arg(c.object);
        return false;
    }
    if (c.positions()) {
        SurroundPanner* panner = mixer_->trackSurround(track);
        if (!panner || !panner->isVisibleTo(mixer_)) {
            if (error) *error = tr("Audio object %1 has no surround panner").arg(c.object);
            return false;
        }
        // As a drag there would move it (held a moment, so Touch and Latch passes write the move), one undo step a
        // stream of moves.
        panner->moveTo(admosc::apply(c, panner->pan()));
    }
    if (c.gainDb) {
        QSlider* fader = mixer_->trackFader(track);
        if (fader) {
            mixer_->setEditMergeKey(QStringLiteral("osc-mixer"));
            hold(fader), fader->setValue(int(std::lround(std::clamp(*c.gainDb, -60.0, 12.0) * 10)));
            mixer_->setEditMergeKey(QString());
        }
    }
    if (c.mute) {
        QToolButton* b = mixer_->trackMute(track);
        if (b && b->isChecked() != *c.mute) b->click();
    }
    return true;
}

bool OscControl::handle(const osc::Message& m, const QHostAddress& source, QString* error) {
    const QHostAddress from = plainAddress(source);
    const QString address = QString::fromStdString(m.address);
    // Montage's own feedback (another Montage's, or its own sent back): never answered.
    if (address.startsWith(QLatin1String("/montage/state/")) || address.startsWith(QLatin1String("/montage/reply/")) ||
        address == QLatin1String("/montage/error"))
        return true;
    // A sender on another computer: the key first, and nothing else until it has sent it.
    Admitted* const sender = from.isLoopback() ? nullptr : letIn(from);
    if (sender) sender->heardMs = now();
    if (!from.isLoopback() && !sender) {
        const auto before = std::find_if(admitted_.begin(), admitted_.end(), [&](const Admitted& a) { return a.from == from; });
        const osc::Value* given = m.args.empty() ? nullptr : &m.args.front();
        QString why;
        if (address != QLatin1String("/montage/key"))
            why = tr("Send /montage/key with this computer's OSC key first");
        else if (key_.isEmpty() || !given || (given->type != 's' && given->type != 'S') ||
                 !sameKey(QByteArray::fromStdString(given->s), key_.toUtf8()))
            why = tr("That is not this computer's OSC key");
        if (!why.isEmpty()) {
            // (not answered: the settings here say so instead; only a computer that had sent the key is told, now and then)
            const qint64 t = now();
            if (before != admitted_.end() && t - before->toldMs >= kTellEveryMs) {
                before->toldMs = t;
                sendError(tr("Send /montage/key with this computer's OSC key again (nothing came from this address for four days)"), from);
            }
            if (t - refusedMs_ >= 1000 || t < refusedMs_) {
                refusedMs_ = t;
                emit refused(from.toString(), why);
            }
            if (error) *error = why;
            emit handled(address, false);
            return false;
        }
        if (before != admitted_.end()) admitted_.erase(before);
        if (admitted_.size() >= kMaxAdmitted)
            admitted_.erase(std::min_element(admitted_.begin(), admitted_.end(), [](const Admitted& a, const Admitted& b) { return a.heardMs < b.heardMs; }));
        admitted_.push_back({from, now()});
        emit handled(address, true);
        return true;
    }
    if (address == QLatin1String("/montage/key")) return true;  // (this computer, or let in already)
    if (from != peer_) playingSent_ = loopSent_ = -1, timecodeSent_.clear();  // (a new receiver gets everything)
    peer_ = from;
    QString err;
    auto fail = [&](const QString& e) {
        err = e;
        return false;
    };
    auto arg = [&](size_t i) -> const osc::Value* { return i < m.args.size() ? &m.args[i] : nullptr; };
    // A button press sends 1 and its release 0 (Companion, TouchOSC): a release does nothing.
    const bool zeroArg = !m.args.empty() && std::string("ihfdTF").find(m.args.front().type) != std::string::npos && m.args.front().number() == 0;
    const bool released = zeroArg &&
                          !address.contains(QLatin1String("/track/")) && !address.startsWith(QLatin1String("/montage/master/")) &&
                          !address.startsWith(QLatin1String("/montage/command/")) &&
                          address != QLatin1String("/montage/loop") && address != QLatin1String("/montage/shuttle") &&
                          address != QLatin1String("/montage/step") && address != QLatin1String("/montage/goto");
    bool ok = true;
    const Sequence* seq = state_->sequence();
    if (admosc::isAdmAddress(m.address)) {
        ok = adm(m, &err);
    } else if (!address.startsWith(QLatin1String("/montage/"))) {
        ok = fail(tr("%1 is not a Montage address (they start /montage/)").arg(address));
    } else if (released) {
        ok = true;
    } else if (address == QLatin1String("/montage/play")) {
        if (program_->isPlaying() && program_->speed() != 1.0) program_->shuttle(0);
        if (!program_->isPlaying()) program_->togglePlay();
    } else if (address == QLatin1String("/montage/stop")) {
        if (program_->isPlaying()) program_->shuttle(0);
    } else if (address == QLatin1String("/montage/playpause")) {
        program_->togglePlay();
    } else if (address == QLatin1String("/montage/rewind")) {
        program_->shuttle(-1);
    } else if (address == QLatin1String("/montage/forward")) {
        program_->shuttle(1);
    } else if (address == QLatin1String("/montage/shuttle")) {
        bool n = false;
        const double d = arg(0) ? arg(0)->number(&n) : 0;
        if (!n) ok = fail(tr("/montage/shuttle takes -1, 0 or 1"));
        else program_->shuttle(d > 0 ? 1 : d < 0 ? -1 : 0);
    } else if (address == QLatin1String("/montage/step")) {
        bool n = false;
        const double d = arg(0) ? arg(0)->number(&n) : 1;
        if (arg(0) && !n) ok = fail(tr("/montage/step takes a number of frames"));
        else if (!program_->isPlaying()) program_->step(int(std::lround(d)));
    } else if (address == QLatin1String("/montage/goto")) {
        if (!seq || !arg(0)) {
            ok = fail(tr("/montage/goto takes a timecode or seconds"));
        } else {
            FrameTime t = 0;
            bool n = false;
            const double secs = arg(0)->number(&n);
            if (n) t = FrameTime(std::llround(secs * seq->fps.num / seq->fps.den));
            else if (!parseTimecode(arg(0)->text(), seq->fps, t)) ok = fail(tr("/montage/goto: \"%1\" is not a timecode").arg(QString::fromStdString(arg(0)->text())));
            if (ok) program_->seek(std::max<FrameTime>(0, t));
        }
    } else if (address == QLatin1String("/montage/start")) {
        program_->seek(0);
    } else if (address == QLatin1String("/montage/end")) {
        if (seq) program_->seek(seq->duration());
    } else if (address == QLatin1String("/montage/in")) {
        state_->setInPoint(state_->playhead());
    } else if (address == QLatin1String("/montage/out")) {
        state_->setOutPoint(state_->playhead());
    } else if (address == QLatin1String("/montage/marker")) {
        if (arg(0) && (arg(0)->type == 's' || arg(0)->type == 'S') && seq) {
            const FrameTime at = state_->playhead();
            const std::string name = arg(0)->s;
            state_->edit(tr("Add Marker"), [at, name](Project&, Sequence& s) {
                edit::addMarker(s, Marker{at, 0, name, "", 0});
                return true;
            });
        } else {
            ok = command(QStringLiteral("marker"), &err);
        }
    } else if (address == QLatin1String("/montage/loop")) {
        const bool want = arg(0) ? arg(0)->truthy() : !program_->loop();
        if (want != program_->loop()) ok = command(QStringLiteral("loop"), &err);
    } else if (address == QLatin1String("/montage/undo")) {
        state_->undo();
    } else if (address == QLatin1String("/montage/redo")) {
        state_->redo();
    } else if (address == QLatin1String("/montage/save")) {
        ok = command(QStringLiteral("save"), &err);
    } else if (address == QLatin1String("/montage/record")) {
        ok = command(QStringLiteral("record"), &err);
    } else if (address == QLatin1String("/montage/previous_edit")) {
        ok = command(QStringLiteral("previousEdit"), &err);
    } else if (address == QLatin1String("/montage/next_edit")) {
        ok = command(QStringLiteral("nextEdit"), &err);
    } else if (address.startsWith(QLatin1String("/montage/command/"))) {
        // A menu command by its Keyboard Shortcuts id, written as an address (or the id itself).
        const QString want = address.mid(17);
        QAction* found = nullptr;
        for (QAction* a : keymap::actions(window_)) {
            const QString id = keymap::idOf(a);
            if (id.isEmpty()) continue;
            // (or by the id it had before its menu text changed, as mappings made then still send it)
            bool match = slug(id) == want || id == want;
            for (const QString& was : keymap::formerIds(id)) match = match || slug(was) == want || was == want;
            if (match) {
                found = a;
                if (a->isEnabled()) break;
            }
        }
        const bool zero = zeroArg;
        if (!found) ok = fail(tr("No menu command at %1").arg(address));
        else if (!found->isEnabled()) ok = fail(tr("%1 is not available now").arg(keymap::idOf(found)));
        else if (found->isCheckable() && arg(0) && arg(0)->type != 'N') {
            // A switch: the value sets it (on or off), as the menu's own tick would.
            if (found->isChecked() != arg(0)->truthy()) found->trigger();
        } else if (!zero) {
            found->trigger();  // (a button's release, 0, does nothing)
        }
    } else if (address.startsWith(QLatin1String("/montage/tool/"))) {
        const QString name = address.mid(14);
        if (name.isEmpty() || name.contains(QLatin1Char('/'))) ok = fail(tr("/montage/tool/<name> names one tool"));
        else ok = runTool(name, m, &err);
    } else if (address.startsWith(QLatin1String("/montage/track/")) || address.startsWith(QLatin1String("/montage/master/"))) {
        // The mixer, as its own controls do it (automation passes record it); a move is one undo step.
        const bool master = address.startsWith(QLatin1String("/montage/master/"));
        const QStringList parts = address.mid(master ? 16 : 15).split(QLatin1Char('/'));
        bool numbered = master;
        const int track = master ? 0 : parts.value(0).toInt(&numbered) - 1;
        const QString what = master ? parts.value(0) : parts.value(1);
        QSlider* fader = master ? mixer_->masterFader() : mixer_->trackFader(track);
        if (!numbered || (!master && parts.size() != 2) || (master && parts.size() != 1) || !fader) {
            ok = fail(tr("No audio track at %1").arg(address));
        } else {
            mixer_->setEditMergeKey(QStringLiteral("osc-mixer"));
            bool n = false;
            const double v = arg(0) ? arg(0)->number(&n) : 0;
            if (what == QLatin1String("volume")) {
                if (!n) ok = fail(tr("%1 takes decibels").arg(address));
                else hold(fader), fader->setValue(int(std::lround(std::clamp(v, -60.0, 12.0) * 10)));
            } else if (!master && (what == QLatin1String("mute") || what == QLatin1String("solo"))) {
                QToolButton* b = what == QLatin1String("mute") ? mixer_->trackMute(track) : mixer_->trackSolo(track);
                if (!b) {
                    ok = fail(tr("No audio track at %1").arg(address));
                } else {
                    const bool want = arg(0) ? arg(0)->truthy() : !b->isChecked();
                    if (b->isChecked() != want) b->click();
                }
            } else if (!master && what == QLatin1String("pan")) {
                QDial* pan = mixer_->trackPan(track);
                if (!n) ok = fail(tr("%1 takes -1 (left) to 1 (right)").arg(address));
                else if (!pan || !pan->isVisibleTo(mixer_)) ok = fail(tr("Track %1 pans in two dimensions").arg(track + 1));
                else hold(pan), pan->setValue(int(std::lround(std::clamp(v, -1.0, 1.0) * 100)));
            } else {
                ok = fail(tr("No mixer control at %1").arg(address));
            }
            mixer_->setEditMergeKey(QString());
        }
    } else {
        ok = fail(tr("No Montage address %1").arg(address));
    }
    if (!ok) sendError(err, peer_);
    if (error) *error = err;
    emit handled(address, ok);
    return ok;
}

}  // namespace montage
