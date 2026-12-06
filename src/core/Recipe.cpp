#include "Recipe.h"

#include <QJsonArray>
#include <algorithm>
#include <cmath>

#include "render/CutRecipes.h"
#include "render/PolishRecipes.h"

namespace montage::ideas {

// ---- Rng -----------------------------------------------------------------------------------------------------------

uint64_t Rng::next() {
    uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

uint64_t Rng::below(uint64_t n) {
    if (n == 0) return 0;
    // Rejection of the top partial range, so every value is equally likely.
    const uint64_t limit = UINT64_MAX - (UINT64_MAX % n);
    for (;;) {
        const uint64_t x = next();
        if (x < limit) return x % n;
    }
}

int64_t Rng::between(int64_t lo, int64_t hi) {
    if (hi <= lo) return lo;
    return lo + int64_t(below(uint64_t(hi - lo) + 1));
}

double Rng::unit() { return double(next() >> 11) * (1.0 / 9007199254740992.0); }

int Rng::weighted(const std::vector<double>& weights) {
    double total = 0;
    for (double w : weights)
        if (w > 0 && std::isfinite(w)) total += w;
    if (!(total > 0)) return -1;
    double at = unit() * total;
    int last = -1;
    for (size_t i = 0; i < weights.size(); ++i) {
        const double w = weights[i];
        if (!(w > 0) || !std::isfinite(w)) continue;
        last = int(i);
        if (at < w) return int(i);
        at -= w;
    }
    return last;
}

uint64_t hash64(const std::string& text) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : text) {
        h ^= c;
        h *= 0x100000001b3ull;
    }
    return h;
}

// ---- Settings ------------------------------------------------------------------------------------------------------

double shotSeconds(Pace pace) {
    switch (pace) {
    case Pace::Calm: return 6;
    case Pace::Steady: return 4;
    case Pace::Lively: return 2.5;
    }
    return 4;
}

std::string shapeName(Shape s) {
    switch (s) {
    case Shape::Widescreen: return "Widescreen";
    case Shape::Vertical: return "Phone";
    case Shape::Square: return "Square";
    }
    return {};
}

std::string paceName(Pace p) {
    switch (p) {
    case Pace::Calm: return "Calm";
    case Pace::Steady: return "Steady";
    case Pace::Lively: return "Lively";
    }
    return {};
}

std::string orderName(Order o) {
    switch (o) {
    case Order::AsShot: return "In the order shot";
    case Order::StrongestFirst: return "Strongest first";
    case Order::AsSaid: return "As said";
    }
    return {};
}

namespace {

const char* shapeKey(Shape s) { return s == Shape::Vertical ? "vertical" : s == Shape::Square ? "square" : "widescreen"; }
const char* paceKey(Pace p) { return p == Pace::Calm ? "calm" : p == Pace::Lively ? "lively" : "steady"; }
const char* orderKey(Order o) { return o == Order::StrongestFirst ? "strongest-first" : o == Order::AsSaid ? "as-said" : "as-shot"; }

}  // namespace

std::string settingsKey(const Settings& s) {
    // Whole milliseconds, so the key (and the seed made from it) never depends on how a double prints.
    return "seconds=" + std::to_string(std::llround(s.seconds * 1000)) + ";shape=" + shapeKey(s.shape) + ";pace=" + paceKey(s.pace) +
           ";order=" + orderKey(s.order) + ";music=" + std::to_string(qulonglong(s.music)) + ";subject=" + s.subject;
}

QJsonObject settingsToJson(const Settings& s) {
    QJsonObject o{{"seconds", s.seconds}, {"shape", shapeKey(s.shape)}, {"pace", paceKey(s.pace)}, {"order", orderKey(s.order)}};
    if (s.music) o["music"] = double(s.music);
    if (!s.subject.empty()) o["subject"] = QString::fromStdString(s.subject);
    return o;
}

Settings settingsFromJson(const QJsonObject& o) {
    Settings s;
    const double sec = o.value("seconds").toDouble(s.seconds);
    if (std::isfinite(sec) && sec > 0) s.seconds = sec;
    const QString shape = o.value("shape").toString(), pace = o.value("pace").toString(), order = o.value("order").toString();
    s.shape = shape == "vertical" ? Shape::Vertical : shape == "square" ? Shape::Square : Shape::Widescreen;
    s.pace = pace == "calm" ? Pace::Calm : pace == "lively" ? Pace::Lively : Pace::Steady;
    s.order = order == "strongest-first" ? Order::StrongestFirst : order == "as-said" ? Order::AsSaid : Order::AsShot;
    // (a whole number from 1 to 2^53 only: a negative, fractional or huge one names no media, and making an id of it is
    // undefined)
    const double music = o.value("music").toDouble(0);
    s.music = music >= 1 && music <= 9007199254740992.0 && music == std::floor(music) ? Id(music) : 0;
    s.subject = o.value("subject").toString().toStdString();
    return s;
}

uint64_t mixSeed(const std::string& recipe, const Settings& s, uint64_t seed) {
    Rng r(hash64(recipe + "\n" + settingsKey(s)) ^ (seed * 0x9E3779B97F4A7C15ull));
    return r.next();
}

// ---- Material ------------------------------------------------------------------------------------------------------

bool MediaAnalysis::operator==(const MediaAnalysis& o) const {
    return liveliness == o.liveliness && sceneCuts == o.sceneCuts && beats.tempo == o.beats.tempo && beats.beats == o.beats.beats &&
           beats.downbeats == o.beats.downbeats && beats.beatsPerBar == o.beats.beatsPerBar && beats.duration == o.beats.duration &&
           loudness == o.loudness && analysed == o.analysed;
}

namespace {

QJsonArray numbers(const std::vector<double>& v) {
    QJsonArray a;
    for (double x : v) a.append(x);
    return a;
}

std::vector<double> numbersFrom(const QJsonValue& v) {
    std::vector<double> out;
    for (const QJsonValue& x : v.toArray())
        if (x.isDouble() && std::isfinite(x.toDouble())) out.push_back(x.toDouble());
    return out;
}

}  // namespace

QJsonObject analysisToJson(const MediaAnalysis& a) {
    QJsonObject o{{"analysed", a.analysed}};
    if (!a.liveliness.empty()) o["liveliness"] = numbers(a.liveliness);
    if (!a.sceneCuts.empty()) o["scene_cuts"] = numbers(a.sceneCuts);
    if (!a.beats.empty())
        o["beats"] = QJsonObject{{"tempo", a.beats.tempo},
                                 {"beats", numbers(a.beats.beats)},
                                 {"downbeats", numbers(a.beats.downbeats)},
                                 {"beats_per_bar", a.beats.beatsPerBar},
                                 {"duration", a.beats.duration}};
    if (a.loudness != 0) o["loudness"] = a.loudness;
    return o;
}

MediaAnalysis analysisFromJson(const QJsonObject& o) {
    MediaAnalysis a;
    a.analysed = o.value("analysed").toBool(false);
    a.liveliness = numbersFrom(o.value("liveliness"));
    a.sceneCuts = numbersFrom(o.value("scene_cuts"));
    const QJsonObject b = o.value("beats").toObject();
    a.beats.tempo = b.value("tempo").toDouble(0);
    a.beats.beats = numbersFrom(b.value("beats"));
    a.beats.downbeats = numbersFrom(b.value("downbeats"));
    a.beats.beatsPerBar = std::clamp(b.value("beats_per_bar").toInt(4), 1, 16);
    a.beats.duration = b.value("duration").toDouble(0);
    a.loudness = o.value("loudness").toDouble(0);
    return a;
}

const MediaAnalysis* Material::analysisOf(Id media) const {
    const auto it = analysis.find(media);
    return it == analysis.end() ? nullptr : &it->second;
}

std::vector<Id> Material::footage() const {
    std::vector<const MediaItem*> list;
    for (const MediaItem& m : project->media) {
        if (m.kind == MediaKind::Sequence || m.subclipOf || m.rating < 0) continue;
        if (!(m.hasVideo || m.kind == MediaKind::Image)) continue;
        if (m.kind != MediaKind::Image && !(m.duration > 0)) continue;
        list.push_back(&m);
    }
    std::stable_sort(list.begin(), list.end(), [](const MediaItem* a, const MediaItem* b) {
        // Unknown recording times go after the known ones.
        if (a->created.empty() != b->created.empty()) return b->created.empty();
        if (a->created != b->created) return a->created < b->created;
        if (a->name != b->name) return a->name < b->name;
        return a->id < b->id;
    });
    std::vector<Id> out;
    for (const MediaItem* m : list) out.push_back(m->id);
    return out;
}

std::vector<Id> Material::music() const {
    std::vector<Id> out;
    for (const MediaItem& m : project->media)
        if (m.kind != MediaKind::Sequence && !m.subclipOf && m.hasAudio && !m.hasVideo && m.kind != MediaKind::Image && m.duration >= kMinMusicSeconds)
            out.push_back(m.id);
    return out;
}

double Material::footageSeconds() const {
    double total = 0;
    for (Id id : footage()) {
        const MediaItem* m = project->findMedia(id);
        total += m->kind == MediaKind::Image ? 5 : m->duration;
    }
    return total;
}

// ---- Recipes -------------------------------------------------------------------------------------------------------

const RecipeList& builtinRecipes() {
    // Each recipe is added here, one line each, as it is built.
    static const RecipeList list = [] {
        RecipeList l;
        addWholeCutRecipes(l);  // render/CutRecipes.h
        for (const auto& r : polish::recipes()) l.push_back(r);  // render/PolishRecipes.h
        return l;
    }();
    return list;
}

double planSeconds(const Project& p, const proposal::EditPlan& plan) {
    const Sequence* s = p.findSequence(proposal::targetOf(p, plan));
    const double fps = s ? s->fpsValue() : 30.0;
    if (!(fps > 0)) return 0;
    if (plan.polished) return double(plan.polished->cut.duration()) / plan.polished->cut.fpsValue();  // (as it holds it)
    int64_t frames = 0;
    for (const proposal::Moment& m : plan.moments) frames += proposal::momentFrames(m, fps);
    return double(frames) / fps;
}

Outcome run(const Recipe& r, const Material& m, const Settings& s, uint64_t seed) {
    Outcome out = r.make(m, s, seed);
    if (!out.cannot.empty()) return out;
    if (out.plan.moments.empty()) {
        out.cannot = "There is not enough footage for this idea";
        return out;
    }
    if (out.plan.proposer.empty()) out.plan.proposer = "ideas/" + r.id();
    if (!out.plan.sequence) out.plan.sequence = m.sequence ? m.sequence : m.p().activeSequence;
    if (out.plan.title.empty()) out.plan.title = templateTitle(r.name(), planSeconds(m.p(), out.plan));
    if (const std::string why = proposal::check(m.p(), out.plan); !why.empty()) {
        out.cannot = why;
        return out;
    }
    if (r.kind() != Kind::Polish && s.seconds > 0 && planSeconds(m.p(), out.plan) > s.seconds * (1 + kLengthTolerance) + 0.5) {
        out.cannot = "The plan is longer than the length asked for";
        return out;
    }
    return out;
}

std::string templateTitle(const std::string& name, double seconds) {
    const long long whole = std::max(1LL, std::llround(seconds));
    std::string len;
    if (whole < 60) len = std::to_string(whole) + (whole == 1 ? " second" : " seconds");
    else {
        const long long min = whole / 60, sec = whole % 60;
        len = std::to_string(min) + (min == 1 ? " minute" : " minutes");
        if (sec) len += " " + std::to_string(sec) + (sec == 1 ? " second" : " seconds");
    }
    return name + ", " + len;
}

}  // namespace montage::ideas
