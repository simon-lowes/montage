// Montage tests — the harness for edit ideas (core/Recipe.h, core/IdeaGenerator.h): small fixture projects described
// in tests/data/ideas/*.json (media with their lengths, recording times, speech, shot descriptions and background
// analysis, made into a project and its Material here, so no media files are needed), the checks every recipe's plan
// must pass, and simple recipes of the tests' own. Any test binary may include it.
//
// A fixture's JSON: {"fps": 30, "media": [{"name", "kind": "video" | "audio" | "image", "duration", "created",
//   "audio" (a video with sound, default true), "rating", "liveliness_seed" (a liveliness curve made from this seed),
//   "scene_cuts": [seconds], "speech": [[start, end, "text"]], "shots": [[start, end, "text"]],
//   "tempo", "beat_offset" (a sound's beats), "loudness"}], "cut": [[media name, in, out]] (a cut already in the
//   sequence)}. Media paths are "/fixtures/<fixture>/<name>", the same everywhere, so fingerprints are too.
#pragma once

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStringList>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/History.h"
#include "core/IdeaGenerator.h"
#include "core/ProjectIO.h"
#include "core/ProposedEdit.h"
#include "core/Recipe.h"
#include "core/StoredAnalysis.h"

namespace ideatest {

using namespace montage;
using namespace montage::ideas;

struct Fixture {
    QString name;
    std::unique_ptr<Project> project = std::make_unique<Project>();
    Material material;
    Id byName(const std::string& n) const {
        for (const MediaItem& m : project->media)
            if (m.name == n) return m.id;
        return 0;
    }
};

inline QString fixtureDir() { return QStringLiteral(MONTAGE_TEST_DATA_DIR "/ideas"); }

inline QStringList fixtureNames() {
    QStringList out;
    for (const QString& f : QDir(fixtureDir()).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) out << f.chopped(5);
    return out;
}

// A liveliness curve the same everywhere: a low hum with a few peaks, from the seed.
inline std::vector<double> makeLiveliness(double seconds, uint64_t seed) {
    Rng r(seed);
    const size_t n = size_t(std::max(1.0, std::floor(seconds / kLivelinessStep)));
    std::vector<double> v(n);
    for (double& x : v) x = 0.1 + 0.2 * r.unit();
    const int peaks = 1 + int(r.below(3));
    for (int k = 0; k < peaks; ++k) {
        const size_t at = size_t(r.below(n));
        for (size_t i = (at > 4 ? at - 4 : 0); i < std::min(n, at + 5); ++i) v[i] += 0.8 - 0.15 * double(i > at ? i - at : at - i);
    }
    return v;
}

inline BeatGrid makeBeats(double seconds, double tempo, double offset) {
    BeatGrid g;
    g.tempo = tempo;
    g.duration = seconds;
    const double period = 60.0 / tempo;
    for (int i = 0;; ++i) {
        const double t = offset + i * period;
        if (t >= seconds) break;
        g.beats.push_back(t);
        if (i % g.beatsPerBar == 0) g.downbeats.push_back(t);
    }
    return g;
}

inline bool loadFixture(const QString& name, Fixture& fx, QString* error = nullptr) {
    QFile f(fixtureDir() + "/" + name + ".json");
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "No fixture " + name;
        return false;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    fx.name = name;
    Project& p = *fx.project;
    p = makeDefaultProject();
    const int fps = o.value("fps").toInt(30);
    p.active()->fps = Rational{fps, 1};
    for (const QJsonValue& v : o.value("media").toArray()) {
        const QJsonObject mo = v.toObject();
        MediaItem m;
        m.id = p.newId();
        m.name = mo.value("name").toString().toStdString();
        m.path = "/fixtures/" + name.toStdString() + "/" + m.name;
        const QString kind = mo.value("kind").toString("video");
        m.kind = kind == "audio" ? MediaKind::Audio : kind == "image" ? MediaKind::Image : MediaKind::Video;
        m.duration = m.kind == MediaKind::Image ? 0 : mo.value("duration").toDouble();
        m.hasVideo = m.kind != MediaKind::Audio;
        m.hasAudio = m.kind == MediaKind::Audio || (m.kind == MediaKind::Video && mo.value("audio").toBool(true));
        if (m.hasVideo) {
            m.width = 1920;
            m.height = 1080;
            m.fps = Rational{fps, 1};
        }
        if (m.hasAudio) {
            m.sampleRate = 48000;
            m.channels = 2;
        }
        m.created = mo.value("created").toString().toStdString();
        m.rating = mo.value("rating").toInt(0);
        if (mo.contains("speech")) {
            auto t = std::make_shared<Transcript>();
            t->language = "en";
            for (const QJsonValue& sv : mo.value("speech").toArray()) {
                const QJsonArray a = sv.toArray();
                TranscriptSegment s;
                s.start = a.at(0).toDouble();
                s.end = a.at(1).toDouble();
                s.text = a.at(2).toString().toStdString();
                const QStringList words = a.at(2).toString().split(' ', Qt::SkipEmptyParts);
                for (int i = 0; i < words.size(); ++i) {
                    TranscriptWord w;
                    w.start = s.start + (s.end - s.start) * i / words.size();
                    w.end = s.start + (s.end - s.start) * (i + 1) / words.size();
                    w.text = words[i].toStdString();
                    s.words.push_back(w);
                }
                t->segments.push_back(s);
            }
            m.transcript = t;
        }
        for (const QJsonValue& sv : mo.value("shots").toArray()) {
            const QJsonArray a = sv.toArray();
            m.shots.push_back(ShotDescription{a.at(0).toDouble(), a.at(1).toDouble(), a.at(2).toString().toStdString()});
        }
        MediaAnalysis an;
        bool any = false;
        if (mo.contains("liveliness_seed")) {
            an.liveliness = makeLiveliness(m.duration, uint64_t(mo.value("liveliness_seed").toInt()));
            any = true;
        }
        for (const QJsonValue& c : mo.value("scene_cuts").toArray()) {
            an.sceneCuts.push_back(c.toDouble());
            any = true;
        }
        if (mo.contains("tempo")) {
            an.beats = makeBeats(m.duration, mo.value("tempo").toDouble(), mo.value("beat_offset").toDouble(0));
            any = true;
        }
        if (mo.contains("loudness")) {
            an.loudness = mo.value("loudness").toDouble();
            any = true;
        }
        if (any) {
            an.analysed = true;
            fx.material.analysis[m.id] = an;
        }
        p.media.push_back(std::move(m));
    }
    fx.material.project = &p;
    fx.material.sequence = p.activeSequence;
    if (o.contains("cut")) {
        proposal::EditPlan cut;
        cut.applyAs = proposal::ApplyAs::Current;
        for (const QJsonValue& cv : o.value("cut").toArray()) {
            const QJsonArray a = cv.toArray();
            cut.moments.push_back({fx.byName(a.at(0).toString().toStdString()), a.at(1).toDouble(), a.at(2).toDouble()});
        }
        std::string why;
        if (!proposal::apply(p, cut, &why)) {
            if (error) *error = QString::fromStdString(why);
            return false;
        }
    }
    return true;
}

// The cut's points (seconds into the cut) where one moment ends and the next begins, as proposal::apply lays them.
inline std::vector<double> cutPoints(const Project& p, const proposal::EditPlan& plan) {
    const Sequence* s = p.findSequence(proposal::targetOf(p, plan));
    const double fps = s->fpsValue();
    std::vector<double> out;
    int64_t at = 0;
    for (size_t i = 0; i + 1 < plan.moments.size(); ++i) {
        const proposal::Moment& m = plan.moments[i];
        at += std::max<int64_t>(1, std::llround(m.out * fps - m.in * fps));
        out.push_back(double(at) / fps);
    }
    return out;
}

// Everything a recipe's plan must be, for these settings and seed ("" when it is, else what is wrong). A recipe may
// say it cannot run; then only that it says so the same way twice is checked.
inline QString checkRecipe(const Material& m, const Recipe& r, const Settings& s, uint64_t seed) {
    const QString where = QStringLiteral("%1 [%2, seed %3]: ").arg(QString::fromStdString(r.id()), QString::fromStdString(settingsKey(s))).arg(seed);
    const Outcome a = run(r, m, s, seed), b = run(r, m, s, seed);
    // The same seed gives the same plan (and the same reason when it cannot run).
    if (!(a.plan == b.plan) || a.cannot != b.cannot || a.why != b.why) return where + "the same seed gave two plans";
    if (!a.ok()) return a.cannot.empty() ? where + "no plan and no reason" : QString();
    const Project& p = m.p();
    const proposal::EditPlan& plan = a.plan;
    if (const std::string why = proposal::check(p, plan); !why.empty()) return where + QString::fromStdString(why);
    if (proposal::fingerprint(p, plan) != proposal::fingerprint(p, b.plan)) return where + "the fingerprint changed";
    if (r.kind() != Kind::Polish && planSeconds(p, plan) > s.seconds * (1 + kLengthTolerance) + 0.5) return where + "longer than asked";
    // Music is only ever music the user added, and only the music asked for.
    if (plan.polish.music) {
        const std::vector<Id> music = m.music();
        if (std::find(music.begin(), music.end(), plan.polish.music) == music.end()) return where + "music the user did not add";
        if (r.kind() != Kind::Polish && plan.polish.music != s.music) return where + "music other than the music asked for";
    }
    // Cut to music: each cut straight on a beat of that music (within a frame), which plays from the cut's start.
    if (r.kind() == Kind::Music && plan.polish.music) {
        const MediaAnalysis* an = m.analysisOf(plan.polish.music);
        if (!an || an->beats.empty()) return where + "a music cut without the music's beats";
        const double frame = 1.0 / p.findSequence(proposal::targetOf(p, plan))->fpsValue();
        for (double t : cutPoints(p, plan)) {
            const auto it = std::lower_bound(an->beats.beats.begin(), an->beats.beats.end(), t - frame);
            if (it == an->beats.beats.end() || std::abs(*it - t) > frame + 1e-9) return where + QStringLiteral("a cut at %1 s is not on a beat").arg(t);
        }
    }
    // A theme keeps the order shot.
    if (r.kind() == Kind::Theme) {
        const std::vector<Id> order = m.footage();
        auto rank = [&](const proposal::Moment& x) { return std::make_pair(std::find(order.begin(), order.end(), x.media) - order.begin(), x.in); };
        for (size_t i = 1; i < plan.moments.size(); ++i)
            if (rank(plan.moments[i]) < rank(plan.moments[i - 1])) return where + "a theme out of the order shot";
    }
    // Previewing changes nothing; using it is one undo step that gives back the project byte for byte.
    Project work = p;
    QTemporaryDir dir;
    const std::string before = dir.filePath("before.montage").toStdString(), after = dir.filePath("after.montage").toStdString();
    if (!saveProject(work, before)) return where + "could not save";
    Project shown;
    Id shownCut = 0;
    std::string err;
    if (!proposal::preview(work, plan, shown, &shownCut, &err)) return where + "preview: " + QString::fromStdString(err);
    if (projectToJson(work) != projectToJson(p)) return where + "preview changed the project";
    History h;
    h.push("Use idea", work);
    const Id made = proposal::apply(work, plan, &err);
    if (!made) return where + "apply: " + QString::fromStdString(err);
    // Each moment's picture with its own sound, linked, nothing laid over it.
    const Sequence& cut = *work.findSequence(made);
    for (const Clip& v : cut.videoTracks.at(0).clips) {
        const MediaItem* mi = work.findMedia(v.mediaId);
        if (!mi || !mi->hasAudio) continue;
        const auto& audio = cut.audioTracks.at(0).clips;
        const bool together = std::any_of(audio.begin(), audio.end(), [&](const Clip& c) {
            return c.mediaId == v.mediaId && c.start == v.start && c.duration == v.duration && c.linkGroup && c.linkGroup == v.linkGroup;
        });
        if (!together) return where + "a picture without its own sound";
    }
    if (!h.undo(work)) return where + "no undo step";
    if (!saveProject(work, after)) return where + "could not save";
    QFile fa(QString::fromStdString(before)), fb(QString::fromStdString(after));
    if (!fa.open(QIODevice::ReadOnly) || !fb.open(QIODevice::ReadOnly) || fa.readAll() != fb.readAll()) return where + "undo did not restore the project";
    return {};
}

// The settings a harness run tries for a recipe: its first choice of everything, then each choice of each setting in
// turn (the rest at their first).
inline std::vector<Settings> harnessSettings(const Choices& c) {
    Settings base;
    if (!c.seconds.empty()) base.seconds = c.seconds.front();
    if (!c.shapes.empty()) base.shape = c.shapes.front();
    if (!c.paces.empty()) base.pace = c.paces.front();
    if (!c.orders.empty()) base.order = c.orders.front();
    if (!c.music.empty()) base.music = c.music.front();
    if (!c.subjects.empty()) base.subject = c.subjects.front();
    std::vector<Settings> out{base};
    auto add = [&](Settings s) {
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };
    for (double x : c.seconds) add([&] { Settings s = base; s.seconds = x; return s; }());
    for (Shape x : c.shapes) add([&] { Settings s = base; s.shape = x; return s; }());
    for (Pace x : c.paces) add([&] { Settings s = base; s.pace = x; return s; }());
    for (Order x : c.orders) add([&] { Settings s = base; s.order = x; return s; }());
    for (Id x : c.music) add([&] { Settings s = base; s.music = x; return s; }());
    for (const std::string& x : c.subjects) add([&] { Settings s = base; s.subject = x; return s; }());
    return out;
}

// Runs every recipe over every fixture with the fixed seeds; the first problem found, or "".
inline QString runHarness(const RecipeList& recipes, const std::vector<uint64_t>& seeds = {1, 2, 3}) {
    for (const QString& name : fixtureNames()) {
        Fixture fx;
        QString err;
        if (!loadFixture(name, fx, &err)) return name + ": " + err;
        for (const auto& r : recipes)
            for (const Settings& s : harnessSettings(r->choices(fx.material)))
                for (uint64_t seed : seeds)
                    if (const QString why = checkRecipe(fx.material, *r, s, seed); !why.isEmpty()) return name + ": " + why;
    }
    return {};
}

// ---- The tests' own recipes ---------------------------------------------------------------------------------------

// The footage laid end to end in the order shot, as a timeline of (media, its seconds).
struct Reel {
    std::vector<std::pair<Id, double>> parts;
    double total = 0;
    explicit Reel(const Material& m) {
        for (Id id : m.footage()) {
            const MediaItem* mi = m.p().findMedia(id);
            const double len = mi->kind == MediaKind::Image ? 5 : mi->duration;
            parts.push_back({id, len});
            total += len;
        }
    }
    // The moment of `len` seconds starting near `at` on the reel, kept inside one media item.
    proposal::Moment at(double pos, double len) const {
        double start = 0;
        for (const auto& [id, plen] : parts) {
            if (pos < start + plen || &parts.back().first == &id) {
                const double l = std::min(len, plen);
                const double in = std::clamp(pos - start, 0.0, plen - l);
                return {id, in, in + l};
            }
            start += plen;
        }
        return {};
    }
};

// Shots spread through the footage in the order shot; how many comes from the length and the pace alone.
class OrderShotRecipe : public Recipe {
public:
    std::string id() const override { return "test-order-shot"; }
    std::string name() const override { return "In the order shot"; }
    Kind kind() const override { return Kind::Moments; }
    Choices choices(const Material& m) const override {
        Choices c;
        for (double x : {30.0, 15.0, 45.0, 60.0, 90.0})
            if (x <= m.footageSeconds()) c.seconds.push_back(x);
        if (c.seconds.empty()) c.seconds.push_back(std::max(1.0, std::floor(m.footageSeconds())));
        c.paces = {Pace::Steady, Pace::Calm, Pace::Lively};
        c.orders = {Order::AsShot, Order::StrongestFirst};
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override {
        Outcome o;
        const Reel reel(m);
        if (reel.parts.empty() || reel.total < 1) {
            o.cannot = "There is no footage yet";
            return o;
        }
        Rng rng(mixSeed(id(), s, seed));
        const double length = std::min(s.seconds, reel.total);
        const int shots = std::max(1, int(std::llround(length / shotSeconds(s.pace))));
        const double each = length / shots, window = reel.total / shots;
        for (int i = 0; i < shots; ++i) o.plan.moments.push_back(reel.at(i * window + rng.unit() * std::max(0.0, window - each), each));
        if (s.order == Order::StrongestFirst) {
            // The liveliest shot first (when liveliness is known), the rest as shot.
            auto score = [&](const proposal::Moment& mo) {
                const MediaAnalysis* a = m.analysisOf(mo.media);
                if (!a || a->liveliness.empty()) return 0.0;
                double best = 0;
                for (size_t k = size_t(mo.in / kLivelinessStep); k < a->liveliness.size() && k * kLivelinessStep < mo.out; ++k)
                    best = std::max(best, a->liveliness[k]);
                return best;
            };
            const auto top = std::max_element(o.plan.moments.begin(), o.plan.moments.end(),
                                              [&](const proposal::Moment& x, const proposal::Moment& y) { return score(x) < score(y); });
            std::rotate(o.plan.moments.begin(), top, top + 1);
        }
        o.why = "Your footage in the order you shot it";
        return o;
    }
};

// Shots changing on the beat of the user's music: spacing from the tempo and the pace, moments from the footage.
class BeatCutRecipe : public Recipe {
public:
    std::string id() const override { return "test-beat-cut"; }
    std::string name() const override { return "Cut to the music"; }
    Kind kind() const override { return Kind::Music; }
    unsigned needs() const override { return NeedBeats; }
    Choices choices(const Material& m) const override {
        Choices c;
        c.seconds = {30, 20, 45};
        c.paces = {Pace::Steady, Pace::Lively, Pace::Calm};
        for (Id id : m.music())
            if (const MediaAnalysis* a = m.analysisOf(id); a && !a->beats.empty()) c.music.push_back(id);
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override {
        Outcome o;
        const MediaAnalysis* a = s.music ? m.analysisOf(s.music) : nullptr;
        if (!a || a->beats.beats.size() < 2) {
            o.cannot = "No music with its beats found yet";
            return o;
        }
        const Reel reel(m);
        if (reel.parts.empty()) {
            o.cannot = "There is no footage yet";
            return o;
        }
        const Sequence* seq = m.p().findSequence(m.sequence ? m.sequence : m.p().activeSequence);
        const double fps = seq->fpsValue();
        const std::vector<double>& beats = a->beats.beats;
        const double period = 60.0 / a->beats.tempo;
        const int every = std::max(1, int(std::llround(shotSeconds(s.pace) / period)));
        Rng rng(mixSeed(id(), s, seed));
        // Cuts on every `every`th beat until the length; each shot's frames from the beats' own frames, so rounding
        // never carries a cut off its beat.
        std::vector<double> cuts;
        for (size_t b = size_t(every); b < beats.size() && beats[b] <= s.seconds; b += size_t(every)) cuts.push_back(beats[b]);
        if (cuts.empty()) cuts.push_back(std::min(beats.back(), s.seconds));
        int64_t prev = 0;
        const double window = reel.total / double(cuts.size());
        for (size_t i = 0; i < cuts.size(); ++i) {
            const int64_t f = std::llround(cuts[i] * fps);
            const double len = double(f - prev) / fps;
            prev = f;
            proposal::Moment mo = reel.at(double(i) * window + rng.unit() * std::max(0.0, window - len), len);
            if (mo.out - mo.in < len - 1e-9) {
                o.cannot = "The shots are too short for the beat";
                return o;
            }
            o.plan.moments.push_back(mo);
        }
        o.plan.polish.music = s.music;
        o.why = "Your clips cut to your music";
        return o;
    }
};

// What is said, in the order it was said: whole sentences from the transcripts, a seeded choice of them.
class SaidRecipe : public Recipe {
public:
    std::string id() const override { return "test-said"; }
    std::string name() const override { return "The story from what is said"; }
    Kind kind() const override { return Kind::Story; }
    unsigned needs() const override { return NeedTranscript; }
    Choices choices(const Material&) const override {
        Choices c;
        c.seconds = {60, 30, 90};
        c.orders = {Order::AsSaid};
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override {
        Outcome o;
        Rng rng(mixSeed(id(), s, seed));
        double total = 0;
        for (Id id : m.footage()) {
            const MediaItem* mi = m.p().findMedia(id);
            if (!mi->transcript) continue;
            for (const TranscriptSegment& seg : mi->transcript->segments) {
                if (rng.below(3) == 0 || seg.end <= seg.start) continue;  // (about a third left out, by the seed)
                if (total + (seg.end - seg.start) > s.seconds) break;
                o.plan.moments.push_back({id, seg.start, seg.end});
                total += seg.end - seg.start;
            }
        }
        if (o.plan.moments.empty()) o.cannot = "Nothing said in the footage yet";
        o.why = "What your clips say, in the order it was said";
        return o;
    }
};

inline RecipeList testRecipes() {
    return {std::make_shared<OrderShotRecipe>(), std::make_shared<BeatCutRecipe>(), std::make_shared<SaidRecipe>()};
}

// The keys of ideas a test dismissed, taken out of the user's dismissed store again when it ends.
struct DismissedGuard {
    std::vector<std::string> keys;
    ~DismissedGuard() {
        for (const std::string& k : keys) proposal::forget(k);
    }
};

}  // namespace ideatest
