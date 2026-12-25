#include "Model.h"

#include <algorithm>
#include <cmath>

#include "AudioChannels.h"
#include "Effects.h"
#include "Expression.h"
#include "core/Numbers.h"
#include "render/Ofx.h"

namespace montage {

// ---------------------------------------------------------------------------
// Param

void keyHandles(const std::vector<Keyframe>& keys, size_t i, double& inDt, double& inDv, double& outDt, double& outDv) {
    inDt = inDv = outDt = outDv = 0;
    if (i >= keys.size()) return;
    const Keyframe& k = keys[i];
    // Automatic: the slope through the neighbours, flat where the curve turns and at the ends.
    double slope = 0;
    if (i > 0 && i + 1 < keys.size()) {
        const Keyframe& a = keys[i - 1];
        const Keyframe& b = keys[i + 1];
        if ((k.v - a.v) * (b.v - k.v) > 0 && b.time() > a.time()) slope = (b.v - a.v) / (b.time() - a.time());
    }
    if (k.inDt != 0 || k.inDv != 0) {
        inDt = k.inDt, inDv = k.inDv;
    } else if (i > 0) {
        inDt = -(k.time() - keys[i - 1].time()) / 3;
        inDv = slope * inDt;
    }
    if (k.outDt != 0 || k.outDv != 0) {
        outDt = k.outDt, outDv = k.outDv;
    } else if (i + 1 < keys.size()) {
        outDt = (keys[i + 1].time() - k.time()) / 3;
        outDv = slope * outDt;
    }
}

// ---- Easing curves ----
// Each curve's "in" form f(u) is below; "out" is 1 - f(1 - u), "in and out" f(2u) / 2 in the first half and
// 1 - f(2 - 2u) / 2 in the second. Exponential: (2^(10u) - 1) / 1023. Logarithmic: 1 - log10(10 - 9u) (slow at first
// as its logarithm falls, the mirror of logarithmic out, log10(1 + 9u)). Sine: 1 - cos(u pi / 2). Circular:
// 1 - sqrt(1 - u^2). Back: u^2 ((s + 1) u - s), s = 1.70158 (a tenth of the way back first). Elastic:
// -2^(10u - 10) sin((10u - 10.75) 2pi / 3), and 0 at 0. Bounce: 1 - bounceOut(1 - u), bounceOut the four arcs of a
// ball dropped on the floor (7.5625 u^2 on [0, 1/2.75), and so on).
namespace {
double bounceOut(double u) {
    const double n = 7.5625, d = 2.75;
    if (u < 1 / d) return n * u * u;
    if (u < 2 / d) return u -= 1.5 / d, n * u * u + 0.75;
    if (u < 2.5 / d) return u -= 2.25 / d, n * u * u + 0.9375;
    return u -= 2.625 / d, n * u * u + 0.984375;
}
// A family's "in" curve (family: 0 exponential, 1 logarithmic, 2 sine, 3 circular, 4 back, 5 elastic, 6 bounce).
double easeIn(int family, double u) {
    switch (family) {
        case 0: return (std::pow(2.0, 10 * u) - 1) / 1023;
        case 1: return 1 - std::log10(10 - 9 * u);
        case 2: return 1 - std::cos(u * M_PI / 2);
        case 3: return 1 - std::sqrt(std::max(0.0, 1 - u * u));
        case 4: {
            const double s = 1.70158;
            return u * u * ((s + 1) * u - s);
        }
        case 5: return u <= 0 ? 0 : u >= 1 ? 1 : -std::pow(2.0, 10 * u - 10) * std::sin((10 * u - 10.75) * 2 * M_PI / 3);
        default: return 1 - bounceOut(1 - u);
    }
}
}  // namespace

bool isEasing(Interp i) { return int(i) >= int(Interp::ExpoIn) && int(i) <= int(Interp::BounceInOut); }

double easeCurve(Interp i, double u) {
    if (!isEasing(i)) return u;
    u = std::clamp(u, 0.0, 1.0);
    const int k = int(i) - int(Interp::ExpoIn), family = k / 3, form = k % 3;
    if (form == 0) return easeIn(family, u);
    if (form == 1) return 1 - easeIn(family, 1 - u);
    return u < 0.5 ? easeIn(family, 2 * u) / 2 : 1 - easeIn(family, 2 - 2 * u) / 2;
}

const std::vector<Interp>& allInterps() {
    static const std::vector<Interp> all = [] {
        std::vector<Interp> v;
        for (int i = 0; i <= int(Interp::BounceInOut); ++i) v.push_back(Interp(i));
        return v;
    }();
    return all;
}

const char* interpName(Interp i) {
    static const char* names[] = {"linear",      "hold",        "smooth",       "bezier",      "expo_in",       "expo_out",
                                  "expo_in_out", "log_in",      "log_out",      "log_in_out",  "sine_in",       "sine_out",
                                  "sine_in_out", "circ_in",     "circ_out",     "circ_in_out", "back_in",       "back_out",
                                  "back_in_out", "elastic_in",  "elastic_out",  "elastic_in_out", "bounce_in",   "bounce_out",
                                  "bounce_in_out"};
    const int k = int(i);
    return k >= 0 && k <= int(Interp::BounceInOut) ? names[k] : "linear";
}

bool interpFromName(const std::string& name, Interp& out) {
    for (Interp i : allInterps())
        if (name == interpName(i)) {
            out = i;
            return true;
        }
    return false;
}

namespace {
// The value of keys at t, holding the first and last values outside them.
double evalKeys(const std::vector<Keyframe>& keys, double t) {
    if (t <= keys.front().time()) return keys.front().v;
    if (t >= keys.back().time()) return keys.back().v;
    auto it = std::upper_bound(keys.begin(), keys.end(), t,
                               [](double tt, const Keyframe& k) { return tt < k.time(); });
    const Keyframe& b = *it;
    const Keyframe& a = *(it - 1);
    if (a.interp == Interp::Hold || b.time() == a.time()) return a.v;
    double u = (t - a.time()) / (b.time() - a.time());
    if (a.interp == Interp::Bezier) {
        // A cubic from a to b through a's out handle and b's in handle, their times kept
        // inside the segment so the curve is a function of time; solved for t by bisection.
        const size_t ia = size_t(it - keys.begin()) - 1;
        double ai, av, aOutDt, aOutDv, bInDt, bInDv, bo1, bo2;
        keyHandles(keys, ia, ai, av, aOutDt, aOutDv);
        keyHandles(keys, ia + 1, bInDt, bInDv, bo1, bo2);
        const double seg = b.time() - a.time();
        const double x1 = std::clamp(aOutDt, 0.0, seg) / seg, x2 = 1 + std::clamp(bInDt, -seg, 0.0) / seg;
        const double y0 = a.v, y1 = a.v + aOutDv, y2 = b.v + bInDv, y3 = b.v;
        auto bez = [](double p0, double p1, double p2, double p3, double s) {
            const double r = 1 - s;
            return r * r * r * p0 + 3 * r * r * s * p1 + 3 * r * s * s * p2 + s * s * s * p3;
        };
        double lo = 0, hi = 1;
        for (int k = 0; k < 50; ++k) {
            const double mid = 0.5 * (lo + hi);
            (bez(0, x1, x2, 1, mid) < u ? lo : hi) = mid;
        }
        return bez(y0, y1, y2, y3, 0.5 * (lo + hi));
    }
    if (a.interp == Interp::Smooth) u = u * u * (3.0 - 2.0 * u);
    else if (isEasing(a.interp)) u = easeCurve(a.interp, u);
    return a.v + (b.v - a.v) * u;
}

}  // namespace

double Param::at(FrameTime t) const {
    const double keyed = keyedAt(t);
    return expr.empty() ? keyed : evaluateExpression(*this, t, keyed);
}

double Param::atTime(double t) const {
    const double keyed = keyedAtTime(t);
    return expr.empty() ? keyed : evaluateExpression(*this, wholeNumber(std::floor(t)), keyed);
}

double Param::keyedAt(FrameTime t) const { return keyedAtTime(double(t)); }

double Param::keyedAtTime(double t) const {
    if (keys.empty()) return value;
    if (repeat != Repeat::Hold && keys.size() >= 2 && t > keys.back().time() && keys.back().time() > keys.front().time()) {
        const double first = keys.front().time(), span = keys.back().time() - first;
        const double cycle = std::floor((t - first) / span), into = (t - first) - cycle * span;
        switch (repeat) {
            case Repeat::Loop: return evalKeys(keys, first + into);
            case Repeat::PingPong: return evalKeys(keys, std::fmod(cycle, 2.0) != 0 ? keys.back().time() - into : first + into);
            case Repeat::Offset: return evalKeys(keys, first + into) + cycle * (keys.back().v - keys.front().v);
            default: break;
        }
    }
    return evalKeys(keys, t);
}

void Param::addKey(FrameTime t, double v, Interp interp) {
    auto it = std::lower_bound(keys.begin(), keys.end(), t,
                               [](const Keyframe& k, FrameTime tt) { return k.t < tt; });
    if (it != keys.end() && it->t == t) {
        it->v = v;
        it->interp = interp;
    } else {
        keys.insert(it, Keyframe{t, v, interp});
    }
}

void Param::addKeyAt(double time, double v, Interp interp) {
    const FrameTime t = wholeNumber(std::floor(time));
    addKey(t, v, interp);
    for (Keyframe& k : keys)
        if (k.t == t) k.sub = std::clamp(time - double(t), 0.0, 0.999999);
}

void Param::set(FrameTime t, double v) {
    if (keys.empty()) {
        value = v;
        return;
    }
    Interp interp = Interp::Linear;
    if (const Keyframe* k = keyAt(t)) interp = k->interp;
    addKey(t, v, interp);
}

bool Param::removeKey(FrameTime t) {
    auto it = std::find_if(keys.begin(), keys.end(), [t](const Keyframe& k) { return k.t == t; });
    if (it == keys.end()) return false;
    if (keys.size() == 1) value = it->v;
    keys.erase(it);
    return true;
}

const Keyframe* Param::keyAt(FrameTime t) const {
    for (const auto& k : keys)
        if (k.t == t) return &k;
    return nullptr;
}

// ---------------------------------------------------------------------------
// Effect

bool Effect::operator==(const Effect& o) const {
    if (id != o.id || type != o.type || enabled != o.enabled || params != o.params || strings != o.strings || node != o.node) return false;
    if (object == o.object) return true;
    return object && o.object && *object == *o.object;
}

double Effect::p(const std::string& name, FrameTime t, double def) const {
    auto it = params.find(name);
    if (it == params.end()) return def;
    return it->second.at(t);
}

double Effect::pAt(const std::string& name, double t, double def) const {
    auto it = params.find(name);
    if (it == params.end()) return def;
    return it->second.atTime(t);
}

std::string Effect::s(const std::string& name, const std::string& def) const {
    auto it = strings.find(name);
    return it == strings.end() ? def : it->second;
}

// ---------------------------------------------------------------------------
// Clip / Sequence / Project

namespace {
// The integral of a parameter's curve from x0 to x1 (continuous form of Param::at).
double integrate(const Param& p, double x0, double x1) {
    const auto& k = p.keys;
    if (k.empty()) return p.value * (x1 - x0);
    // Antiderivative with G(first key) = 0.
    auto G = [&](double x) {
        if (x <= double(k.front().t)) return k.front().v * (x - double(k.front().t));
        double cum = 0;
        for (size_t i = 0; i + 1 < k.size(); ++i) {
            const Keyframe& a = k[i];
            const Keyframe& b = k[i + 1];
            const double dt = double(b.t - a.t);
            if (dt <= 0) continue;
            const double u = std::min(1.0, (x - double(a.t)) / dt);
            double part;
            if (a.interp == Interp::Hold) part = a.v * u;
            else if (a.interp == Interp::Smooth) part = a.v * u + (b.v - a.v) * (u * u * u - u * u * u * u / 2);
            else if (isEasing(a.interp)) {
                // (Simpson's rule over 64 steps: the curves have no common antiderivative.)
                const int n = 64;
                double sum = 0;
                for (int j = 0; j <= n; ++j) {
                    const double x = u * j / n;
                    sum += (j == 0 || j == n ? 1 : j % 2 ? 4 : 2) * easeCurve(a.interp, x);
                }
                part = a.v * u + (b.v - a.v) * sum * u / (3 * n);
            } else part = a.v * u + (b.v - a.v) * u * u / 2;
            if (x <= double(b.t)) return cum + part * dt;
            cum += part * dt;
        }
        return cum + k.back().v * (x - double(k.back().t));
    };
    return G(x1) - G(x0);
}
}  // namespace

bool Clip::ramped() const {
    if (reverse || timing.empty()) return false;
    auto it = timing.params.find("speed");
    return it != timing.params.end() && (it->second.animated() || it->second.value != 100);
}

double Clip::speedAt(double local) const {
    if (!ramped()) return speed;
    const Param& p = timing.params.at("speed");
    if (!p.animated()) return speed * p.value / 100;
    return speed * std::max(0.0, integrate(p, local, local + 1e-6) / 1e-6) / 100;
}

double Clip::sourceOffset(double local) const {
    if (!ramped()) return local * speed;
    return speed * integrate(timing.params.at("speed"), 0, local) / 100;
}

double Clip::sourceAt(double local) const {
    if (reverse) return double(sourceIn) + (double(duration - 1) - local) * speed;
    return double(sourceIn) + sourceOffset(local);
}

double Clip::sourceFrameAt(FrameTime t) const { return sourceAt(double(t - start)); }

FrameTime Clip::markerFrame(const Marker& m) const {
    const double local = localForSource(double(m.t));
    const FrameTime f = FrameTime(std::llround(local));
    return f >= 0 && f < duration ? start + f : -1;
}

double Clip::localForSource(double source) const {
    if (reverse) return double(duration - 1) - (source - sourceIn) / speed;
    const double want = source - sourceIn;
    if (!ramped()) return want / speed;
    // The offset grows with time (speeds are positive): bisect.
    double lo = 0, hi = 1;
    if (want < 0) {
        lo = want / std::max(1e-6, speedAt(0));
        hi = 0;
    } else {
        while (sourceOffset(hi) < want && hi < 1e9) hi *= 2;
    }
    for (int i = 0; i < 60; ++i) {
        const double mid = (lo + hi) / 2;
        (sourceOffset(mid) < want ? lo : hi) = mid;
    }
    return (lo + hi) / 2;
}

FrameTime Sequence::duration() const {
    FrameTime d = 0;
    for (const auto* list : {&videoTracks, &audioTracks})
        for (const auto& tr : *list)
            if (!tr.clips.empty()) d = std::max(d, tr.clips.back().end());
    return d;
}

MediaItem* Project::findMedia(Id id) {
    for (auto& m : media)
        if (m.id == id) return &m;
    return nullptr;
}
const MediaItem* Project::findMedia(Id id) const { return const_cast<Project*>(this)->findMedia(id); }

Sequence* Project::findSequence(Id id) {
    for (auto& s : sequences)
        if (s.id == id) return &s;
    return nullptr;
}
const Sequence* Project::findSequence(Id id) const { return const_cast<Project*>(this)->findSequence(id); }

Track* trackAt(Sequence& s, TrackRef r) {
    auto& list = r.kind == TrackKind::Video ? s.videoTracks : s.audioTracks;
    if (r.index < 0 || r.index >= int(list.size())) return nullptr;
    return &list[size_t(r.index)];
}

const Track* trackAt(const Sequence& s, TrackRef r) { return trackAt(const_cast<Sequence&>(s), r); }

std::vector<TrackRef> allTracks(const Sequence& s) {
    std::vector<TrackRef> out;
    for (int i = 0; i < int(s.videoTracks.size()); ++i) out.push_back({TrackKind::Video, i});
    for (int i = 0; i < int(s.audioTracks.size()); ++i) out.push_back({TrackKind::Audio, i});
    return out;
}

Track makeTrack(Project& p, TrackKind kind, const std::string& name) {
    Track t;
    t.id = p.newId();
    t.kind = kind;
    t.name = name;
    return t;
}

Sequence makeSequence(Project& p, const std::string& name, int w, int h, Rational fps, int videoTracks,
                      int audioTracks) {
    Sequence s;
    s.id = p.newId();
    s.name = name;
    s.width = w;
    s.height = h;
    s.fps = fps;
    for (int i = 0; i < videoTracks; ++i)
        s.videoTracks.push_back(makeTrack(p, TrackKind::Video, "V" + std::to_string(i + 1)));
    for (int i = 0; i < audioTracks; ++i)
        s.audioTracks.push_back(makeTrack(p, TrackKind::Audio, "A" + std::to_string(i + 1)));
    return s;
}

FrameTime mediaFrames(const MediaItem& m, const Sequence& seq) {
    if (m.kind == MediaKind::Image) return kInfiniteFrames;
    if (m.kind == MediaKind::Sequence) return kInfiniteFrames;  // resolved by callers that know the project
    return std::max<FrameTime>(1, wholeNumber(std::floor(m.duration * seq.fpsValue() + 1e-6)));
}

Clip makeClip(Project& p, const MediaItem& media, TrackKind kind, const Sequence& seq) {
    Clip c;
    c.id = p.newId();
    c.mediaId = media.id;
    c.name = media.name;
    FrameTime len = mediaFrames(media, seq);
    if (media.kind == MediaKind::Sequence) {
        if (const Sequence* nested = p.findSequence(media.sequenceId)) len = std::max<FrameTime>(1, nested->duration());
    }
    if (len >= kInfiniteFrames) len = FrameTime(std::llround(5.0 * seq.fpsValue()));  // stills default to 5 s
    c.duration = len;
    c.motion = makeEffect(p, "transform");
    // A picture shown at its own size with an odd width or height in an even frame (a screen recording of 1366x767, in the
    // 1366x768 sequence made for it) would sit half a pixel off, every line of it mixed with the next: it is set against
    // the top or left edge instead, so its pixels are the sequence's.
    if (kind == TrackKind::Video && media.width > 0 && media.height > 0 &&
        std::min(double(seq.width) / media.width, double(seq.height) / media.height) == 1.0) {
        if ((seq.width - media.width) & 1) c.motion.params["pos_x"].value = -0.5;
        if ((seq.height - media.height) & 1) c.motion.params["pos_y"].value = -0.5;
    }
    c.audio = makeEffect(p, "volume");
    c.timing = makeEffect(p, "time");
    if (kind == TrackKind::Audio) c.channels = newClipChannels(media);
    return c;
}

Clip makeGeneratorClip(Project& p, const std::string& generatorType, FrameTime duration) {
    Clip c;
    c.id = p.newId();
    ofx::PluginDesc plugin;
    if (ofx::isOfxType(generatorType) &&
        ofx::Registry::instance().find(generatorType.substr(std::char_traits<char>::length(ofx::kTypePrefix)), plugin) && plugin.generator()) {
        // An OpenFX generator plug-in (render/Ofx.h).
        c.generator = ofx::makeEffect(p, plugin);
        c.name = plugin.label;
    } else {
        c.generator = makeEffect(p, generatorType);
        if (const EffectInfo* info = findEffectInfo(generatorType)) c.name = info->displayName;
    }
    c.duration = std::max<FrameTime>(1, duration);
    c.motion = makeEffect(p, "transform");
    c.audio = makeEffect(p, "volume");
    c.timing = makeEffect(p, "time");
    return c;
}

Project makeDefaultProject() {
    Project p;
    Sequence s = makeSequence(p, "Sequence 1", 1920, 1080, Rational{30, 1});
    p.activeSequence = s.id;
    p.sequences.push_back(std::move(s));
    return p;
}

}  // namespace montage
