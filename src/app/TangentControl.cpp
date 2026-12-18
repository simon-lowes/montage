#include "TangentControl.h"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <cmath>

#include "EditorState.h"
#include "Keymap.h"
#include "PlaybackController.h"
#include "core/ColorWarp.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/GradeGraph.h"
#include "render/Compositor.h"
#include "render/Processing.h"

namespace montage {

namespace {

const ParamInfo* effectParam(const std::string& effect, const std::string& name) {
    if (const EffectInfo* info = findEffectInfo(effect))
        for (const ParamInfo& p : info->params)
            if (p.name == name) return &p;
    return nullptr;
}

// The HDR Palette's zone controls a zone menu's pick drives, and the Curves channels a channel menu picks.
const char* kZoneControls[] = {"exposure", "saturation", "r", "g", "b", "range", "falloff"};
const char* kChannels[][2] = {{"master", "Master"}, {"red", "Red"}, {"green", "Green"}, {"blue", "Blue"}};
constexpr int kCurvePoints = 5;  // at inputs 0, 1/4, 1/2, 3/4, 1

std::string zoneParam(int zone, const std::string& control) {
    const auto& zones = hdrZones();
    return zones.empty() ? control : std::string(zones[size_t(std::clamp(zone, 0, int(zones.size()) - 1))].name) + "_" + control;
}

// A curve's points ("x,y x,y..."), and its value at `x`: the point there, else the curve through them.
std::vector<std::pair<double, double>> curvePoints(const std::string& text) {
    std::vector<std::pair<double, double>> pts;
    for (const QString& tok : QString::fromStdString(text).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        const QStringList xy = tok.split(QLatin1Char(','));
        bool okX = false, okY = false;
        const double x = xy.size() == 2 ? xy[0].toDouble(&okX) : 0, y = xy.size() == 2 ? xy[1].toDouble(&okY) : 0;
        if (okX && okY && std::isfinite(x) && std::isfinite(y)) pts.push_back({std::clamp(x, 0.0, 1.0), y});
    }
    std::sort(pts.begin(), pts.end());
    return pts;
}
double curveAt(const std::string& text, double x) {
    for (const auto& [px, py] : curvePoints(text))
        if (std::fabs(px - x) < 1e-6) return py;
    const std::vector<float> lut = buildCurve(text, 1024);
    return lut[size_t(std::lround(std::clamp(x, 0.0, 1.0) * 1024))];
}
std::string curveWith(const std::string& text, double x, double y) {
    std::vector<std::pair<double, double>> pts = curvePoints(text);
    pts.erase(std::remove_if(pts.begin(), pts.end(), [&](const auto& p) { return std::fabs(p.first - x) < 1e-6; }), pts.end());
    pts.push_back({x, y});
    std::sort(pts.begin(), pts.end());
    QStringList out;
    // (six figures: the panel's increments come as floats, whose further figures mean nothing)
    for (const auto& [px, py] : pts) out << QString::number(px, 'g', 6) + QLatin1Char(',') + QString::number(py, 'g', 6);
    return out.join(QLatin1Char(' ')).toStdString();
}

// A stable id from a name (FNV-1a), in a range of its own.
uint32_t hashed(uint32_t base, const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return base | (h & 0x00FFFFFF);
}

// The effect of a type the clip's node grades with (its first, on or off): the clip's own, or its shared node's.
const Effect* nodeEffect(const Sequence& s, const Clip& c, int node, const std::string& type) {
    if (node)
        for (const Effect* e : gradeNodeEffects(s, c, node))
            if (e->type == type) return e;
    if (!node)
        for (const Effect& e : c.effects)
            if (e.type == type && e.node == 0) return &e;
    return nullptr;
}

// The effects a node's Color Correct goes in (the shared node's for a shared node).
std::vector<Effect>* nodeEffects(Sequence& s, Clip& c, int node) {
    if (const GradeNode* n = node ? findGradeNode(c.grade, node) : nullptr; n && n->shared) {
        for (SharedNode& sn : s.sharedNodes)
            if (sn.id == n->shared) return &sn.effects;
        return nullptr;
    }
    return &c.effects;
}

// A control's name on the panels' small displays (nine letters): "Lift R" for "Lift (Red)".
std::string shortName(const std::string& label) {
    const size_t open = label.find(" (");
    if (open != std::string::npos && open + 2 < label.size()) return label.substr(0, std::min<size_t>(open, 7)) + " " + label[open + 2];
    return label.substr(0, 9);
}

const char* kBuiltIns[][2] = {{"tangent:play", QT_TRANSLATE_NOOP("TangentControl", "Play / Stop")},
                              {"tangent:next_node", QT_TRANSLATE_NOOP("TangentControl", "Next Node")},
                              {"tangent:previous_node", QT_TRANSLATE_NOOP("TangentControl", "Previous Node")},
                              {"tangent:next_mode", QT_TRANSLATE_NOOP("TangentControl", "Next Mode")},
                              {"tangent:previous_mode", QT_TRANSLATE_NOOP("TangentControl", "Previous Mode")},
                              {"tangent:mode:primaries", QT_TRANSLATE_NOOP("TangentControl", "Primaries Mode")},
                              {"tangent:mode:hdr", QT_TRANSLATE_NOOP("TangentControl", "HDR Palette Mode")},
                              {"tangent:mode:curves", QT_TRANSLATE_NOOP("TangentControl", "Curves Mode")},
                              {"tangent:mode:warper", QT_TRANSLATE_NOOP("TangentControl", "Colour Warper Mode")}};

// A map's menu names and their ids.
uint32_t menuOf(const std::string& target) {
    if (target == "menu:node") return TangentControl::kNodeMenu;
    if (target == "menu:hdr_zone") return TangentControl::kZoneMenu;
    if (target == "menu:curve_channel") return TangentControl::kChannelMenu;
    if (target == "menu:warper_spoke") return TangentControl::kSpokeMenu;
    if (target == "menu:warper_ring") return TangentControl::kRingMenu;
    return 0;
}

}  // namespace

// A control the panels drive.
struct TangentControl::Param {
    enum Kind { Number, Zone, CurvePoint, Warp } kind = Number;
    std::string name;     // as parameterId names it
    std::string effect;   // its effect
    std::string control;  // Number: the effect's control; Zone: the zone's ("exposure"); Warp: hue, saturation or luma;
                          // CurvePoint: "mix" unused
    int point = 0;        // CurvePoint
    std::string label, group;
    double min = 0, max = 1, step = 0.01, def = 0;
};

TangentControl::TangentControl(EditorState* state, QWidget* window, Hooks hooks, QObject* parent)
    : QObject(parent), state_(state), window_(window), hooks_(std::move(hooks)) {
    retry_ = new QTimer(this);
    retry_->setInterval(5000);
    connect(retry_, &QTimer::timeout, this, &TangentControl::tryConnect);
    watch_ = new QTimer(this);
    watch_->setInterval(200);
    connect(watch_, &QTimer::timeout, this, &TangentControl::watch);
    buildParameters();
}

TangentControl::~TangentControl() = default;

uint32_t TangentControl::parameterId(const std::string& name) { return hashed(0x03000000, name); }

uint32_t TangentControl::modeId(const std::string& key) {
    const auto& modes = tangent::panelModes();
    for (size_t i = 0; i < modes.size(); ++i)
        if (key == modes[i].key) return kMode + uint32_t(i);
    return 0;
}

QString TangentControl::mode() const {
    const auto& modes = tangent::panelModes();
    const size_t i = mode_ - kMode;
    return i < modes.size() ? QString::fromLatin1(modes[i].key) : QString();
}

void TangentControl::setMode(const QString& key) {
    if (const uint32_t id = modeId(key.toStdString())) switchMode(id, true);
}

void TangentControl::buildParameters() {
    parameters_.clear();
    params_.clear();
    auto add = [&](Param p, const std::string& alias = {}) {
        auto shared = std::make_shared<const Param>(std::move(p));
        uint32_t id = parameterId(shared->name);
        while (parameters_.count(id)) id = 0x03000000 | ((id + 1) & 0x00FFFFFF);  // (two names hashed alike)
        parameters_[id] = shared->name;
        params_[shared->name] = shared;
        if (!alias.empty()) params_[alias] = shared;
    };
    auto numbers = [&](const char* effect, const char* group, bool percent) {
        if (const EffectInfo* info = findEffectInfo(effect))
            for (const ParamInfo& pi : info->params) {
                if (!(pi.kind == ParamKind::Number || (percent && pi.kind == ParamKind::Percent))) continue;
                Param p;
                p.effect = effect;
                p.control = pi.name;
                // (Color Correct's by their own names, as maps made before know them)
                const std::string full = std::string(effect) + "." + pi.name;
                p.name = std::string(effect) == "color_correct" ? pi.name : full;
                p.label = pi.label;
                p.group = group;
                p.min = pi.min, p.max = pi.max, p.step = pi.step > 0 ? pi.step : 0.01, p.def = pi.def;
                add(p, p.name == full ? std::string() : full);
            }
    };
    numbers("color_correct", "Primaries", false);
    numbers("hdr_palette", "HDR Palette", true);
    // The zone picked on the zone menu.
    for (const char* control : kZoneControls)
        if (const ParamInfo* pi = effectParam("hdr_palette", zoneParam(0, control))) {
            Param p;
            p.kind = Param::Zone;
            p.effect = "hdr_palette";
            p.control = control;
            p.name = std::string("hdr_palette.zone.") + control;
            const std::string l = pi->label.substr(pi->label.find(' ') + 1);  // ("Black Exposure (stops)": "Exposure (stops)")
            p.label = "Zone " + l;
            p.group = "Zone";
            p.min = pi->min, p.max = pi->max, p.step = pi->step > 0 ? pi->step : 0.01, p.def = pi->def;
            add(p);
        }
    numbers("curves", "Curves", true);
    for (int k = 0; k < kCurvePoints; ++k) {
        Param p;
        p.kind = Param::CurvePoint;
        p.effect = "curves";
        p.point = k;
        p.name = "curves.point." + std::to_string(k);
        p.label = "Curve at " + std::to_string(k * 25) + "%";
        p.group = "Curves";
        p.min = 0, p.max = 1, p.step = 0.002, p.def = k / double(kCurvePoints - 1);
        add(p);
    }
    numbers("color_warper", "Colour Warper", true);
    for (const auto& [control, label, lo, hi, step] : {std::tuple{"hue", "Warp Hue (degrees)", -180.0, 180.0, 0.5},
                                                       std::tuple{"saturation", "Warp Saturation", -1.0, 1.0, 0.005},
                                                       std::tuple{"luma", "Warp Brightness (stops)", -2.0, 2.0, 0.01}}) {
        Param p;
        p.kind = Param::Warp;
        p.effect = "color_warper";
        p.control = control;
        p.name = std::string("color_warper.") + control;
        p.label = label;
        p.group = "Colour Warper";
        p.min = lo, p.max = hi, p.step = step, p.def = 0;
        add(p);
    }
}

const TangentControl::Param* TangentControl::param(const std::string& name) const {
    const auto it = params_.find(name);
    return it == params_.end() ? nullptr : it->second.get();
}

std::vector<std::string> TangentControl::parameterNames() const {
    std::vector<std::string> names;
    for (const auto& [id, name] : parameters_) names.push_back(name);
    return names;
}

uint32_t TangentControl::actionId(const QString& command) const {
    auto it = actionIds_.find(command);
    return it == actionIds_.end() ? 0 : it->second;
}

QString TangentControl::folder() const {
    if (!folder_.isEmpty()) return folder_;
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/tangent");
}

bool TangentControl::isConnected() const { return introduced_ && socket_ && socket_->state() == QAbstractSocket::ConnectedState; }

void TangentControl::setEnabled(bool on) {
    enabled_ = on;
    if (on) {
        tryConnect();
        retry_->start();
    } else {
        retry_->stop();
        watch_->stop();
        if (QTcpSocket* sock = socket_) {
            socket_ = nullptr;
            introduced_ = false;
            sock->disconnect(this);
            sock->abort();
            sock->deleteLater();
            emit connectionChanged();
        }
    }
}

void TangentControl::tryConnect() {
    if (!enabled_ || socket_) return;
    socket_ = new QTcpSocket(this);
    connect(socket_, &QTcpSocket::readyRead, this, &TangentControl::readHub);
    connect(socket_, &QTcpSocket::connected, this, [this] { error_.clear(); });
    connect(socket_, &QTcpSocket::disconnected, this, &TangentControl::lost);
    connect(socket_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (!socket_) return;
        error_ = tr("Tangent Hub is not running (%1)").arg(socket_->errorString());
        lost();
    });
    decoder_ = {};
    socket_->connectToHost(QStringLiteral("127.0.0.1"), port_);
}

void TangentControl::lost() {
    if (!socket_) return;
    QTcpSocket* sock = socket_;
    socket_ = nullptr;
    sock->disconnect(this);
    sock->deleteLater();
    introduced_ = false;
    shuttle_ = 0;
    panels_.clear();
    watch_->stop();
    emit connectionChanged();
}

void TangentControl::send(const std::string& bytes) {
    if (socket_ && socket_->state() == QAbstractSocket::ConnectedState) socket_->write(bytes.data(), qint64(bytes.size()));
}

void TangentControl::readHub() {
    if (!socket_) return;
    const QByteArray bytes = socket_->readAll();
    std::vector<tangent::HubMessage> messages;
    std::string err;
    const bool ok = decoder_.feed(std::string(bytes.constData(), size_t(bytes.size())), messages, &err);
    for (const tangent::HubMessage& m : messages) handle(m);
    if (!ok) {
        error_ = QString::fromStdString(err);
        if (socket_) socket_->abort();
    }
}

QString TangentControl::actionCommand(uint32_t id) const {
    if (auto it = actions_.find(id); it != actions_.end()) return it->second;
    if (!window_) return {};
    for (QAction* a : keymap::actions(window_))
        for (const QString& was : keymap::formerIds(keymap::idOf(a)))
            if (hashed(0x05000000, was.toStdString()) == id) return keymap::idOf(a);
    return {};
}

void TangentControl::buildActions() {
    actions_.clear();
    actionIds_.clear();
    auto add = [&](const QString& command) {
        uint32_t id = hashed(0x05000000, command.toStdString());
        while (actions_.count(id)) id = 0x05000000 | ((id + 1) & 0x00FFFFFF);  // (two names hashed alike)
        actions_[id] = command;
        actionIds_[command] = id;
    };
    for (const auto& b : kBuiltIns) add(QString::fromLatin1(b[0]));
    if (window_)
        for (QAction* a : keymap::actions(window_)) add(keymap::idOf(a));
}

tangent::ControlSystem TangentControl::controls() const {
    tangent::ControlSystem cs;
    for (const tangent::PanelMode& m : tangent::panelModes()) cs.modes.push_back({modeId(m.key), m.name});
    auto control = [](uint32_t id, const Param& p) {
        tangent::Control c;
        c.id = id;
        c.name = p.label;
        c.shortName = shortName(p.label);
        c.min = p.min, c.max = p.max, c.step = p.step;
        return c;
    };
    auto menu = [](uint32_t id, const char* name) {
        tangent::Control c;
        c.kind = tangent::Control::Menu;
        c.id = id;
        c.name = name;
        return c;
    };
    // Each effect's group, in the order offered; the zone's controls in a group of their own with the zone menu.
    std::map<std::string, tangent::Group> groups;
    for (const char* g : {"Primaries", "HDR Palette", "Zone", "Curves", "Colour Warper"}) groups[g].name = g;
    for (const auto& [id, name] : parameters_)
        if (const Param* p = param(name)) groups[p->group].controls.push_back(control(id, *p));
    // (in the effects' own order, not the ids')
    for (auto& [name, g] : groups) {
        auto rank = [this](const tangent::Control& c) {
            const Param* p = param(parameters_.at(c.id));
            int at = 0;
            if (const EffectInfo* info = p ? findEffectInfo(p->effect) : nullptr)
                for (const ParamInfo& pi : info->params) {
                    if (pi.name == p->control) break;
                    ++at;
                }
            return std::pair{p ? int(p->kind) : 0, p && p->kind == Param::CurvePoint ? p->point : p && p->kind == Param::Zone ? int(std::find_if(std::begin(kZoneControls), std::end(kZoneControls), [&](const char* z) { return p->control == z; }) - std::begin(kZoneControls)) : at};
        };
        std::stable_sort(g.controls.begin(), g.controls.end(), [&](const tangent::Control& a, const tangent::Control& b) { return rank(a) < rank(b); });
    }
    tangent::Group& primaries = groups["Primaries"];
    std::map<std::string, std::vector<uint32_t>> wheels;  // lift, gamma, gain: r, g, b, then the master
    for (const tangent::Control& c : primaries.controls) {
        const std::string& name = parameters_.at(c.id);
        const std::string wheel = name.substr(0, name.find('_'));
        if (wheel == "lift" || wheel == "gamma" || wheel == "gain") wheels[wheel].push_back(c.id);
    }
    for (const char* w : {"lift", "gamma", "gain"}) {
        std::vector<uint32_t> m = wheels[w];
        if (m.size() == 4) std::rotate(m.begin(), m.begin() + 1, m.end());  // (the master after red, green, blue)
        std::string name = w;
        name[0] = char(std::toupper(name[0]));
        primaries.bindings.push_back({name, m});
    }
    cs.groups.push_back(primaries);
    tangent::Group hdr = groups["HDR Palette"];
    tangent::Group zone = groups["Zone"];
    zone.controls.insert(zone.controls.begin(), menu(kZoneMenu, "HDR Zone"));
    hdr.groups.push_back(zone);
    cs.groups.push_back(hdr);
    tangent::Group curves = groups["Curves"];
    curves.controls.insert(curves.controls.begin(), menu(kChannelMenu, "Curve Channel"));
    cs.groups.push_back(curves);
    tangent::Group warper = groups["Colour Warper"];
    warper.controls.insert(warper.controls.begin(), {menu(kSpokeMenu, "Warp Spoke"), menu(kRingMenu, "Warp Ring")});
    cs.groups.push_back(warper);
    tangent::Group nodes{"Nodes", {}, {}, {}};
    nodes.controls.push_back(menu(kNodeMenu, "Node"));
    cs.groups.push_back(nodes);
    // Commands, by menu.
    tangent::Group commands{"Commands", {}, {}, {}};
    std::map<QString, tangent::Group> menus;
    for (const auto& [id, command] : actions_) {
        tangent::Control a;
        a.kind = tangent::Control::Action;
        a.id = id;
        QString group, label;
        bool builtIn = false;
        for (const auto& b : kBuiltIns)
            if (command == QLatin1String(b[0])) builtIn = true, group = tr("Montage"), label = tr(b[1]);
        if (!builtIn) {
            QAction* act = window_ ? keymap::find(window_, command) : nullptr;
            group = command.section('/', 0, 0);
            label = act ? act->text().remove('&') : command.section('/', 1);
        }
        a.name = label.toStdString();
        menus[group].name = group.toStdString();
        menus[group].controls.push_back(a);
    }
    for (auto& [name, g] : menus) {
        std::sort(g.controls.begin(), g.controls.end(), [](const tangent::Control& a, const tangent::Control& b) { return a.name < b.name; });
        commands.groups.push_back(std::move(g));
    }
    cs.groups.push_back(commands);
    return cs;
}

void TangentControl::introduce() {
    buildActions();
    const QString dir = folder();
    QDir().mkpath(dir);
    auto write = [&](const QString& name, const std::string& text) {
        QFile f(dir + QLatin1Char('/') + name);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(text.data(), qint64(text.size()));
    };
    write(QStringLiteral("controls.xml"), tangent::controlsXml(controls()));
    const auto [mapName, map] = tangent::emptyMap();
    if (!QFile::exists(dir + QLatin1Char('/') + QString::fromStdString(mapName))) write(QString::fromStdString(mapName), map);
    loadMaps();
    send(tangent::applicationDefinition("Montage", QDir::toNativeSeparators(dir).toStdString(), ""));
    send(tangent::modeValue(mode_));
    introduced_ = true;
    displayed_.clear();
    watched_.clear();
    watch();
    watch_->start();
    emit connectionChanged();
}

TangentControl::Target TangentControl::target() const {
    Target t;
    const Sequence* s = state_->sequence();
    if (!s) return t;
    auto picture = [&](Id id) -> const Clip* {
        const auto loc = edit::locate(*s, id);
        return loc && loc->track.kind == TrackKind::Video ? edit::clipById(*s, id) : nullptr;
    };
    const Clip* c = state_->primaryClip() ? picture(state_->primaryClip()->id) : nullptr;
    if (!c) {
        const std::vector<bool> mattes = hiddenMatteTracks(*s, state_->playhead());
        for (int i = int(s->videoTracks.size()) - 1; i >= 0 && !c; --i)
            if (!s->videoTracks[size_t(i)].muted && !mattes[size_t(i)])
                if (const Clip* under = edit::clipAt(*s, TrackRef{TrackKind::Video, i}, state_->playhead()); under && under->enabled) c = under;
    }
    if (!c) return t;
    t.clip = c->id;
    t.at = std::clamp<FrameTime>(state_->playhead() - c->start, 0, std::max<FrameTime>(0, c->duration - 1));
    if (!c->grade.empty()) {
        const int picked = state_->primaryClip() && state_->primaryClip()->id == c->id ? state_->selectedGradeNode() : 0;
        const GradeNode* n = picked ? findGradeNode(c->grade, picked) : nullptr;
        if (n && n->kind == "corrector") {
            t.node = picked;
        } else {
            for (int key : gradeOrder(c->grade))
                if (const GradeNode* k = findGradeNode(c->grade, key); k && k->kind == "corrector") {
                    t.node = key;
                    break;
                }
        }
    }
    return t;
}

double TangentControl::value(const std::string& name) const { return value(name, target()); }

double TangentControl::value(const std::string& name, const Target& t) const {
    const Param* p = param(name);
    return p ? value(*p, t) : 0;
}

double TangentControl::value(const Param& p, const Target& t) const {
    const ParamInfo* zoneInfo = p.kind == Param::Zone ? effectParam(p.effect, zoneParam(zone_, p.control)) : nullptr;
    const double def = zoneInfo ? zoneInfo->def : p.def;
    const Sequence* s = state_->sequence();
    if (!t.clip || !s) return def;
    const Clip* c = edit::clipById(const_cast<Sequence&>(*s), t.clip);
    const Effect* e = c ? nodeEffect(*s, *c, t.node, p.effect) : nullptr;
    if (!e) return def;
    switch (p.kind) {
        case Param::Number:
            return e->p(p.control, t.at, def);
        case Param::Zone:
            return e->p(zoneParam(zone_, p.control), t.at, def);
        case Param::CurvePoint:
            return curveAt(e->s(kChannels[channel_][0], "0,0 1,1"), p.point / double(kCurvePoints - 1));
        case Param::Warp: {
            ColorWarp w;
            if (!parseColorWarp(e->s("mesh"), w)) return 0;
            const WarpPoint at = w.at(spoke_, ring_);
            return p.control == "hue" ? at.dh : p.control == "saturation" ? at.ds : at.dl;
        }
    }
    return def;
}

bool TangentControl::change(const std::string& name, double to, bool reset, const QString& named) {
    const Param* found = param(name);
    if (!found) return false;
    const Param p = *found;
    const Target t = target();
    if (!t.clip) {
        state_->message(tr("Select a clip to grade"), 3000);
        return false;
    }
    if (!reset && !std::isfinite(to)) return false;
    const ParamInfo* zoneInfo = p.kind == Param::Zone ? effectParam(p.effect, zoneParam(zone_, p.control)) : nullptr;
    const double def = zoneInfo ? zoneInfo->def : p.def;
    const double v = reset ? def : std::clamp(to, p.min, p.max);
    const QString label = named.isEmpty() ? tr("%1 (Tangent)").arg(QString::fromStdString(zoneInfo ? zoneInfo->label : p.label)) : named;
    // (a run of turns on the node, a trackball's three colours interleaved, is one undo step)
    const QString key = QStringLiteral("tangent:%1:%2").arg(t.clip).arg(t.node);
    const int zone = zone_, channel = channel_, spoke = spoke_, ring = ring_;
    return state_->edit(label, [t, p, v, zone, channel, spoke, ring](Project& project, Sequence& s) {
        Clip* c = edit::clipById(s, t.clip);
        std::vector<Effect>* effects = c ? nodeEffects(s, *c, t.node) : nullptr;
        if (!effects) return false;
        const bool shared = effects != &c->effects;
        Effect* e = nullptr;
        for (Effect& x : *effects)
            if (x.type == p.effect && (shared || x.node == t.node)) {
                e = &x;
                break;
            }
        if (!e) {
            Effect made = makeEffect(project, p.effect);
            if (!shared) made.node = t.node;
            effects->push_back(made);
            e = &effects->back();
        }
        switch (p.kind) {
            case Param::Number:
                e->params[p.control].set(t.at, v);
                break;
            case Param::Zone:
                e->params[zoneParam(zone, p.control)].set(t.at, v);
                break;
            case Param::CurvePoint: {
                const std::string ch = kChannels[channel][0];
                e->strings[ch] = curveWith(e->s(ch, "0,0 1,1"), p.point / double(kCurvePoints - 1), v);
                break;
            }
            case Param::Warp: {
                ColorWarp w;
                if (!parseColorWarp(e->s("mesh"), w)) w = {};
                WarpPoint at = w.at(spoke, ring);
                at.spoke = spoke;
                at.ring = ring;
                (p.control == "hue" ? at.dh : p.control == "saturation" ? at.ds : at.dl) = v;
                w.set(at);
                e->strings["mesh"] = colorWarpToString(w);
                break;
            }
        }
        return true;
    }, key);
}

void TangentControl::sendValue(uint32_t id) {
    auto it = parameters_.find(id);
    if (it == parameters_.end()) return;
    const Param* p = param(it->second);
    if (!p) return;
    const ParamInfo* zoneInfo = p->kind == Param::Zone ? effectParam(p->effect, zoneParam(zone_, p->control)) : nullptr;
    const double v = value(*p, target());
    send(tangent::parameterValue(id, float(v), std::fabs(v - (zoneInfo ? zoneInfo->def : p->def)) < 1e-9));
}

void TangentControl::sendMenu(uint32_t id) {
    std::string text;
    bool atDefault = false;
    if (id == kZoneMenu) {
        const auto& zones = hdrZones();
        text = zones.empty() ? std::string() : zones[size_t(std::clamp(zone_, 0, int(zones.size()) - 1))].label;
        atDefault = zone_ == 0;
    } else if (id == kChannelMenu) {
        text = kChannels[channel_][1];
        atDefault = channel_ == 0;
    } else if (id == kSpokeMenu) {
        text = std::to_string(spoke_ * 360 / kWarpSpokes) + " deg";
        atDefault = spoke_ == 0;
    } else if (id == kRingMenu) {
        text = "Sat " + std::to_string(ring_ * 100 / kWarpRings) + "%";
        atDefault = ring_ == kWarpRings;
    } else if (id == kNodeMenu) {
        const Target t = target();
        const Sequence* s = state_->sequence();
        const Clip* c = s && t.clip ? edit::clipById(const_cast<Sequence&>(*s), t.clip) : nullptr;
        text = "Clip";
        if (c && t.node)
            if (const GradeNode* n = findGradeNode(c->grade, t.node)) text = gradeNodeName(*n);
        if (!c) text = "No clip";
    } else {
        return;
    }
    send(tangent::menuString(id, text, atDefault));
}

QString TangentControl::targetName(const std::string& target) const {
    if (target.rfind("action:", 0) == 0) {
        const QString command = QString::fromStdString(target.substr(7));
        for (const auto& b : kBuiltIns)
            if (command == QLatin1String(b[0])) return tr(b[1]);
        QAction* a = window_ ? keymap::find(window_, command) : nullptr;
        return a ? a->text().remove('&') : command.section('/', 1);
    }
    if (const uint32_t menu = menuOf(target)) {
        static const std::map<uint32_t, const char*> names{
            {kNodeMenu, "Node"}, {kZoneMenu, "Zone"}, {kChannelMenu, "Channel"}, {kSpokeMenu, "Spoke"}, {kRingMenu, "Ring"}};
        return QString::fromLatin1(names.at(menu));
    }
    if (const Param* p = param(target)) {
        if (p->kind == Param::Zone)
            if (const ParamInfo* zi = effectParam(p->effect, zoneParam(zone_, p->control))) return QString::fromStdString(shortName(zi->label));
        return QString::fromStdString(shortName(p->label));
    }
    return {};
}

void TangentControl::sendDisplay(const Target& t) {
    const Sequence* s = state_->sequence();
    const Clip* c = s && t.clip ? edit::clipById(const_cast<Sequence&>(*s), t.clip) : nullptr;
    std::vector<std::string> lines;
    if (!c) {
        lines = {"Montage", "No clip"};
    } else {
        lines.push_back(c->name.empty() ? "Clip" : c->name);
        const GradeNode* n = t.node ? findGradeNode(c->grade, t.node) : nullptr;
        lines.push_back(n ? gradeNodeName(*n) : std::string("Color Correct"));
    }
    // (beyond Primaries, the mode and what its menus picked)
    const QString m = mode();
    if (m == QLatin1String("hdr")) lines.push_back("HDR: " + std::string(hdrZones().at(size_t(zone_)).label));
    else if (m == QLatin1String("curves")) lines.push_back(std::string("Curves: ") + kChannels[channel_][1]);
    else if (m == QLatin1String("warper"))
        lines.push_back("Warper: " + std::to_string(spoke_ * 360 / kWarpSpokes) + " deg, sat " + std::to_string(ring_ * 100 / kWarpRings) + "%");
    QString shown;
    for (const std::string& l : lines) shown += QString::fromStdString(l) + QLatin1Char('\n');
    if (shown == displayed_) return;
    displayed_ = shown;
    send(tangent::displayText(lines));
}

void TangentControl::watch() {
    if (!introduced_) return;
    // What the panels show: the clip, its node, and its values there.
    const Target t = target();
    sendDisplay(t);
    // (while playing, the Hub is told once playback stops, not at every tick a keyframed grade or the next clip changes
    // the values)
    if (PlaybackController* c = hooks_.controller ? hooks_.controller() : nullptr; c && c->isPlaying() && !watched_.isEmpty()) return;
    QString now = QStringLiteral("%1/%2/").arg(t.clip).arg(t.node);
    for (const auto& [id, name] : parameters_) now += QString::number(value(name, t), 'g', 9) + QLatin1Char(',');
    if (now != watched_) {
        const bool first = watched_.isEmpty();
        watched_ = now;
        if (!first) send(tangent::allChange());
    }
}

void TangentControl::switchMode(uint32_t id, bool tellHub) {
    if (id < kMode || id - kMode >= tangent::panelModes().size()) id = mode_;
    mode_ = id;
    if (tellHub) send(tangent::modeValue(mode_));
    displayed_.clear();
    if (introduced_) sendDisplay(target());
    for (const auto& [panel, p] : panels_) writePanelDisplays(panel);
}

void TangentControl::stepMenu(uint32_t menu, int steps, bool reset, bool wrap) {
    const int dir = steps < 0 ? -1 : 1;
    // (the pick `dir` on from `at` in `lo`..`hi`)
    auto step = [&](int at, int lo, int hi) { return wrap ? lo + ((at + dir - lo) % (hi - lo + 1) + (hi - lo + 1)) % (hi - lo + 1) : std::clamp(at + dir, lo, hi); };
    if (menu == kNodeMenu) {
        tangent::HubMessage m;
        m.command = reset ? tangent::MenuReset : tangent::MenuChange;
        m.id = kNodeMenu;
        m.steps = dir;
        handle(m);
        return;
    }
    if (menu == kZoneMenu) zone_ = reset ? 0 : step(zone_, 0, int(hdrZones().size()) - 1);
    else if (menu == kChannelMenu) channel_ = reset ? 0 : step(channel_, 0, int(std::size(kChannels)) - 1);
    else if (menu == kSpokeMenu) spoke_ = reset ? 0 : (spoke_ + dir + kWarpSpokes) % kWarpSpokes;  // (round the hues)
    else if (menu == kRingMenu) ring_ = reset ? kWarpRings : step(ring_, 1, kWarpRings);
    else return;
    sendMenu(menu);
    // (the controls on the pick have other values now)
    send(tangent::allChange());
    watched_.clear();
    watch();
    displayed_.clear();
    sendDisplay(target());
    for (const auto& [panel, p] : panels_) writePanelDisplays(panel);
}

void TangentControl::command(const QString& id, bool on) {
    if (!on) return;
    if (id == QLatin1String("tangent:play")) {
        if (PlaybackController* c = hooks_.controller ? hooks_.controller() : nullptr) c->togglePlay();
        return;
    }
    if (id == QLatin1String("tangent:next_node") || id == QLatin1String("tangent:previous_node")) {
        stepMenu(kNodeMenu, id == QLatin1String("tangent:next_node") ? 1 : -1);
        return;
    }
    if (id == QLatin1String("tangent:next_mode") || id == QLatin1String("tangent:previous_mode")) {
        const uint32_t n = uint32_t(tangent::panelModes().size());
        const uint32_t i = mode_ - kMode;
        switchMode(kMode + (id == QLatin1String("tangent:next_mode") ? (i + 1) % n : (i + n - 1) % n), true);
        return;
    }
    if (id.startsWith(QLatin1String("tangent:mode:"))) {
        setMode(id.mid(13));
        return;
    }
    if (QAction* a = window_ ? keymap::find(window_, id) : nullptr; a && a->isEnabled()) a->trigger();
}

void TangentControl::loadMaps() {
    maps_.clear();
    mapProblems_.clear();
    const QString dir = folder() + QStringLiteral("/maps");
    QDir().mkpath(dir + QStringLiteral("/defaults"));
    // The defaults written out to start one's own from (each time: they follow Montage's).
    for (const tangent::PanelMap& m : tangent::defaultPanelMaps()) {
        QFile f(dir + QStringLiteral("/defaults/") + QString::fromStdString(m.panel) + QStringLiteral(".json"));
        const std::string json = tangent::panelMapJson(m);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(json.data(), qint64(json.size()));
        maps_[m.panel] = m;
    }
    // The user's own, in the maps folder: each in place of its panel's default.
    for (const QFileInfo& fi : QDir(dir).entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly) || f.size() > (4 << 20)) continue;
        tangent::PanelMap m;
        std::string why;
        if (tangent::parsePanelMap(f.readAll().toStdString(), m, &why)) maps_[m.panel] = std::move(m);
        else {
            mapProblems_ << fi.fileName() + QStringLiteral(": ") + QString::fromStdString(why);
            state_->message(tr("Panel map %1 not used: %2").arg(fi.fileName(), QString::fromStdString(why)), 6000);
        }
    }
}

const tangent::PanelMap* TangentControl::panelMap(const std::string& panel) const {
    if (const auto it = maps_.find(panel); it != maps_.end()) return &it->second;
    return maps_.empty() ? tangent::defaultPanelMap(panel) : nullptr;
}

void TangentControl::writePanelDisplays(uint32_t panel) {
    const auto it = panels_.find(panel);
    if (!introduced_ || it == panels_.end() || !it->second.known || it->second.displays == 0) return;
    const Panel& p = it->second;
    const tangent::PanelMap* map = panelMap(p.type);
    const std::string key = mode().toStdString();
    auto write = [&](uint32_t display, uint32_t line, const QString& text) {
        if (line >= std::max(1u, p.lines)) return;
        // (padded to the line's width, so what was there before goes)
        std::string t = tangent::ascii(text.toStdString(), p.chars ? p.chars : 32);
        if (p.chars) t.resize(p.chars, ' ');
        send(tangent::unmanagedDisplayWrite(panel, display, line, 0, t));
    };
    // The first display: the mode and the clip; then each encoder's display: what it drives and its value.
    const Target t = target();
    const Sequence* s = state_->sequence();
    const Clip* c = s && t.clip ? edit::clipById(const_cast<Sequence&>(*s), t.clip) : nullptr;
    const auto& modes = tangent::panelModes();
    write(0, 0, QStringLiteral("Montage ") + QString::fromLatin1(modes[mode_ - kMode].name));
    write(0, 1, c ? QString::fromStdString(c->name) : QStringLiteral("No clip"));
    for (uint32_t d = 1; d < p.displays && d - 1 < p.encoders; ++d) {
        const std::string target = map ? map->encoder(key, d - 1) : std::string();
        write(d, 0, targetName(target));
        QString shown;
        if (const Param* prm = param(target)) shown = QString::number(value(*prm, t), 'f', 3);
        else if (const uint32_t menu = menuOf(target); menu == kZoneMenu) shown = QString::fromLatin1(hdrZones().at(size_t(zone_)).label);
        else if (menu == kChannelMenu) shown = QString::fromLatin1(kChannels[channel_][1]);
        else if (menu == kSpokeMenu) shown = QString::number(spoke_ * 360 / kWarpSpokes);
        else if (menu == kRingMenu) shown = QString::number(ring_ * 100 / kWarpRings) + QLatin1Char('%');
        write(d, 1, shown);
    }
}

void TangentControl::unmanaged(const tangent::HubMessage& m) {
    auto it = panels_.find(m.panel);
    if (it == panels_.end()) return;  // (not a panel the Hub named)
    Panel& p = it->second;
    switch (m.command) {
        case tangent::UnmanagedPanelCapabilities:
            p.buttons = m.buttons, p.encoders = m.encoders, p.displays = m.displays, p.lines = m.displayLines, p.chars = m.displayChars;
            p.known = true;
            writePanelDisplays(m.panel);
            return;
        case tangent::PanelConnectionState:
            p.known = false;
            if (m.connected) send(tangent::unmanagedPanelCapabilitiesRequest(m.panel));
            return;
        case tangent::UnmanagedDisplayRefresh:
            writePanelDisplays(m.panel);
            return;
        default:
            break;
    }
    if (!p.known) send(tangent::unmanagedPanelCapabilitiesRequest(m.panel));  // (its displays, once it says)
    const tangent::PanelMap* map = panelMap(p.type);
    if (!map) return;
    const std::string key = mode().toStdString();
    if (m.command == tangent::UnmanagedEncoderChange) {
        const std::string target = map->encoder(key, m.id);
        if (const uint32_t menu = menuOf(target)) {
            if (m.increment != 0) stepMenu(menu, m.increment < 0 ? -1 : 1);
        } else if (const Param* prm = param(target); prm && m.increment != 0) {
            // (a turn's increment counted in the control's steps)
            change(target, value(target) + double(m.increment) * prm->step, false);
            watched_.clear();
            watch();
        }
    } else if (m.command == tangent::UnmanagedButtonDown || m.command == tangent::UnmanagedButtonUp) {
        const bool down = m.command == tangent::UnmanagedButtonDown;
        const std::string target = map->button(key, m.id);
        if (target.rfind("action:", 0) == 0) {
            command(QString::fromStdString(target.substr(7)), down);
        } else if (!down) {
            return;
        } else if (const uint32_t menu = menuOf(target)) {
            stepMenu(menu, 1, false, true);  // (round the list: a button steps one way)
        } else if (param(target)) {
            change(target, 0, true);  // (a press puts it back)
            watched_.clear();
            watch();
        }
    }
    writePanelDisplays(m.panel);
}

void TangentControl::handle(const tangent::HubMessage& m) {
    switch (m.command) {
        case tangent::InitiateComms:
            panels_.clear();
            for (const auto& [type, id] : m.panels) panels_[id] = Panel{tangent::panelTypeName(type)};
            introduce();
            break;
        case tangent::ParameterChange:
            if (auto it = parameters_.find(m.id); it != parameters_.end()) {
                if (m.increment != 0) change(it->second, value(it->second) + double(m.increment), false);
                sendValue(m.id);
                watched_.clear();  // (its own change: the Hub knows)
                watch();
            }
            break;
        case tangent::ParameterReset:
            if (auto it = parameters_.find(m.id); it != parameters_.end()) {
                change(it->second, 0, true);
                sendValue(m.id);
                watched_.clear();
                watch();
            }
            break;
        case tangent::ParameterValueRequest:
            sendValue(m.id);
            break;
        case tangent::MenuChange:
        case tangent::MenuReset:
            if (m.id == kNodeMenu) {
                const Target t = target();
                const Sequence* s = state_->sequence();
                const Clip* c = s && t.clip ? edit::clipById(const_cast<Sequence&>(*s), t.clip) : nullptr;
                if (c && !c->grade.empty() && state_->primaryClip() && state_->primaryClip()->id == c->id) {
                    std::vector<int> correctors;
                    for (int key : gradeOrder(c->grade))
                        if (const GradeNode* n = findGradeNode(c->grade, key); n && n->kind == "corrector") correctors.push_back(key);
                    if (!correctors.empty()) {
                        int i = int(std::find(correctors.begin(), correctors.end(), t.node) - correctors.begin());
                        i = m.command == tangent::MenuReset ? 0 : std::clamp(i + (m.steps < 0 ? -1 : 1), 0, int(correctors.size()) - 1);
                        state_->selectGradeNode(correctors[size_t(i)]);
                    }
                }
                sendMenu();
                watched_.clear();
                watch();
            } else if (m.steps != 0 || m.command == tangent::MenuReset) {
                stepMenu(m.id, m.steps, m.command == tangent::MenuReset);
            }
            break;
        case tangent::MenuStringRequest:
            sendMenu(m.id);
            break;
        case tangent::ActionOn:
        case tangent::ActionOff:
            if (const QString c = actionCommand(m.id); !c.isEmpty()) command(c, m.command == tangent::ActionOn);
            break;
        case tangent::ModeChange:
            // (a mode of Montage's: the Hub's maps follow it; any other: told the one it is in)
            switchMode(m.id, true);
            break;
        case tangent::Transport: {
            PlaybackController* c = hooks_.controller ? hooks_.controller() : nullptr;
            if (!c) break;
            if (m.jog) {
                shuttle_ = 0;
                if (c->isPlaying()) c->pause();
                c->step(m.jog);
            }
            if (m.shuttle) {
                if (!c->isPlaying()) shuttle_ = 0;  // (stopped some other way since: from the middle again)
                // (the ring's turns add up: 1, 2, 4... 32 times either way, back to the middle to stop)
                shuttle_ = std::clamp(shuttle_ + m.shuttle, -6, 6);
                if (shuttle_ == 0) c->pause();
                else c->setSpeed((shuttle_ < 0 ? -1.0 : 1.0) * double(1 << (std::abs(shuttle_) - 1)));
            }
            break;
        }
        case tangent::UnmanagedPanelCapabilities:
        case tangent::UnmanagedButtonDown:
        case tangent::UnmanagedButtonUp:
        case tangent::UnmanagedEncoderChange:
        case tangent::UnmanagedDisplayRefresh:
        case tangent::PanelConnectionState:
            unmanaged(m);
            break;
        default:
            break;
    }
}

}  // namespace montage
