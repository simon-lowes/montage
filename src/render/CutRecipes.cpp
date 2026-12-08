#include "CutRecipes.h"

#include <QDateTime>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <set>

#include "core/Captions.h"
#include "core/TextStats.h"
#include "core/Transcript.h"
#include "core/TranscriptEdit.h"
#include "core/VisualIndex.h"
#include "media/Reframe.h"
#include "media/VisualSearch.h"
#include "render/Highlights.h"
#include "render/Shorts.h"

namespace montage::ideas {

namespace {

using proposal::Moment;

// A moment with what it is worth to its recipe and where it comes in the order shot.
struct Scored {
    Moment m;
    double score = 0;
    size_t order = 0;  // the media's place in Material::footage()
    double seconds() const { return m.out - m.in; }
};

double fpsOf(const Material& m) {
    const Id id = m.sequence ? m.sequence : m.p().activeSequence;
    const Sequence* s = m.p().findSequence(id);
    const double fps = s ? s->fpsValue() : 30.0;
    return fps > 0 ? fps : 30.0;
}

// The longest a plan of these settings is made (a little under what ideas::run allows, for frame rounding).
double limitOf(const Settings& s) { return s.seconds * (1 + kLengthTolerance * 0.6); }

double total(const std::vector<Scored>& v) {
    double t = 0;
    for (const Scored& x : v) t += x.seconds();
    return t;
}

size_t orderOf(const std::vector<Id>& footage, Id id) { return size_t(std::find(footage.begin(), footage.end(), id) - footage.begin()); }

void inOrderShot(std::vector<Scored>& v) {
    std::stable_sort(v.begin(), v.end(), [](const Scored& a, const Scored& b) { return a.order != b.order ? a.order < b.order : a.m.in < b.m.in; });
}

// The strongest moment first, the rest as they were.
void strongestFirst(std::vector<Scored>& v) {
    if (v.empty()) return;
    size_t best = 0;
    for (size_t i = 1; i < v.size(); ++i)
        if (v[i].score > v[best].score) best = i;
    std::rotate(v.begin(), v.begin() + long(best), v.begin() + long(best) + 1);
}

// The weakest moments left out until the cut fits the length (one always stays).
void keepWithin(std::vector<Scored>& v, double limit) {
    while (v.size() > 1 && total(v) > limit) {
        size_t worst = 0;
        for (size_t i = 1; i < v.size(); ++i)
            if (v[i].score < v[worst].score) worst = i;
        v.erase(v.begin() + long(worst));
    }
}

// A seeded weight for each kLivelinessStep window of `windows`, the same through each stretch of `block` windows: two
// stretches in five count for 0.3, the rest for 0.85 to 1.15. Other seeds then favour other stretches among the
// lively ones, so ideas from the same footage differ, while the liveliest still win most often.
std::vector<double> seededStretches(Rng& rng, size_t windows, size_t block) {
    std::vector<double> out(windows, 1.0);
    double f = 1;
    for (size_t w = 0; w < windows; ++w) {
        if (w % block == 0) f = rng.below(5) < 2 ? 0.3 : 0.85 + 0.3 * rng.unit();
        out[w] = f;
    }
    return out;
}

// The seed for recipes whose order setting only reorders the moments they take: the same moments whatever the order.
uint64_t seedOf(const std::string& recipe, const Settings& s, uint64_t seed) {
    Settings any = s;
    any.order = Order::AsShot;
    return mixSeed(recipe, any, seed);
}

Outcome cannot(const std::string& why) {
    Outcome o;
    o.cannot = why;
    return o;
}

Outcome planOf(const std::vector<Scored>& v, const Settings& s, const std::string& why) {
    Outcome o;
    for (const Scored& x : v) o.plan.moments.push_back(x.m);
    shapeOf(s.shape, o.plan.shapeW, o.plan.shapeH);
    o.why = why;
    return o;
}

// A content word's stem (as render/Shorts matches a topic), a short plural too ("dogs", "cats": the stemmer leaves
// words that short as they are).
std::string stemOf(const std::string& key) {
    std::string k = stemWord(key);
    if (k.size() >= 4 && k.size() <= 5 && k.back() == 's' && k[k.size() - 2] != 's') k.pop_back();
    return k;
}

// The content words of a text, stemmed.
std::set<std::string> keysOf(const std::string& text) {
    std::set<std::string> out;
    for (const std::string& k : wordKeys(text))
        if (!isStopWord(k)) out.insert(stemOf(k));
    return out;
}

bool hasTranscript(const MediaItem& m) { return m.transcript && m.transcript->wordCount() > 0; }

// What the generator would otherwise work out again for every idea it looks for, kept for the session (bounded: the
// oldest let go; shared between threads): a theme's words as the visual search model reads them, and where the
// subject of a stretch of footage is.
template <class T>
class Kept {
public:
    explicit Kept(size_t most) : most_(most) {}
    bool find(const std::string& key, T& out) {
        std::lock_guard lock(mutex_);
        const auto it = map_.find(key);
        if (it == map_.end()) return false;
        out = it->second;
        return true;
    }
    void keep(const std::string& key, T value) {
        std::lock_guard lock(mutex_);
        if (map_.insert_or_assign(key, std::move(value)).second) order_.push_back(key);
        while (order_.size() > most_) {
            map_.erase(order_.front());
            order_.pop_front();
        }
    }

private:
    std::mutex mutex_;
    std::map<std::string, T> map_;
    std::deque<std::string> order_;
    size_t most_;
};

std::vector<float> textQuery(const std::string& subject) {
    static auto* kept = new Kept<std::vector<float>>(64);
    std::vector<float> q;
    if (kept->find(subject, q)) return q;
    if (std::shared_ptr<ClipModel> model = ClipModel::load()) q = model->text(subject);
    if (!q.empty()) kept->keep(subject, q);
    return q;
}

// The subject's smoothed path through media seconds `in` to `out` of a file, looked at every half second (it is
// smoothed over 0.8 seconds, so closer looks change little and cost a decode each), kept by the file as it is now.
std::vector<SubjectPoint> subjectPath(const std::string& path, double in, double out, const std::atomic<bool>* cancel) {
    static auto* kept = new Kept<std::vector<SubjectPoint>>(256);
    const QFileInfo fi(QString::fromStdString(path));
    const std::string key = path + '\n' + std::to_string(static_cast<long long>(fi.size())) + '\n' +
                            std::to_string(static_cast<long long>(fi.lastModified().toMSecsSinceEpoch())) + '\n' +
                            std::to_string(std::llround(in * 1000)) + '\n' + std::to_string(std::llround(out * 1000));
    std::vector<SubjectPoint> found;
    if (kept->find(key, found)) return found;
    found = smoothSubjectPath(findSubject(path, in, out, 0.5, {}, cancel), 0.8);
    if (!(cancel && cancel->load())) kept->keep(key, found);  // (stopped part way: not kept)
    return found;
}

// Videos with something said in them, in the order shot.
std::vector<Id> spokenFootage(const Material& m) {
    std::vector<Id> out;
    for (Id id : m.footage())
        if (const MediaItem* mi = m.p().findMedia(id); mi && mi->kind == MediaKind::Video && mi->hasAudio && hasTranscript(*mi)) out.push_back(id);
    return out;
}

std::vector<double> lengthsUpTo(double most, std::vector<double> lengths) {
    std::vector<double> out;
    for (double l : lengths)
        if (l <= most + 1e-9) out.push_back(l);
    if (out.empty() && !lengths.empty()) out.push_back(lengths.front());
    return out;
}

// ---- The recipes ---------------------------------------------------------------------------------------------------

class BestMoments : public Recipe {
public:
    std::string id() const override { return "best-moments"; }
    std::string name() const override { return "Best moments"; }
    Kind kind() const override { return Kind::Moments; }
    unsigned needs() const override { return NeedLiveliness; }
    double suits(const Material& m) const override {
        size_t videos = 0;
        for (Id id : m.footage())
            if (const MediaItem* mi = m.p().findMedia(id); mi && mi->kind == MediaKind::Video) ++videos;
        return videos ? std::min(1.0, 0.4 + 0.15 * double(videos)) : 0.0;
    }
    Choices choices(const Material& m) const override {
        Choices c;
        c.seconds = lengthsUpTo(m.footageSeconds() * 0.6, {15, 30, 45, 60});
        c.paces = {Pace::Calm, Pace::Steady, Pace::Lively};
        c.orders = {Order::AsShot, Order::StrongestFirst};
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override { return bestMomentsPlan(m, s, seed); }
};

class MusicCut : public Recipe {
public:
    std::string id() const override { return "music-cut"; }
    std::string name() const override { return "Cut to the music"; }
    Kind kind() const override { return Kind::Music; }
    unsigned needs() const override { return NeedBeats; }
    double suits(const Material& m) const override { return m.music().empty() || m.footage().empty() ? 0.0 : 1.0; }
    Choices choices(const Material& m) const override {
        Choices c;
        double longest = 0;
        for (Id id : m.music())
            if (const MediaItem* mi = m.p().findMedia(id)) longest = std::max(longest, mi->duration);
        c.seconds = lengthsUpTo(std::min(longest, m.footageSeconds()), {15, 30, 45, 60});
        c.paces = {Pace::Calm, Pace::Steady, Pace::Lively};
        c.orders = {Order::AsShot};
        c.music = m.music();
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override { return musicCutPlan(m, s, seed); }
};

class Story : public Recipe {
public:
    std::string id() const override { return "story"; }
    std::string name() const override { return "Story from what is said"; }
    Kind kind() const override { return Kind::Story; }
    unsigned needs() const override { return NeedTranscript; }
    double suits(const Material& m) const override {
        // Talking footage: about two words a second through the footage suits it fully.
        size_t words = 0;
        for (Id id : spokenFootage(m)) words += m.p().findMedia(id)->transcript->wordCount();
        const double seconds = m.footageSeconds();
        return seconds > 0 ? std::min(1.0, double(words) / (2 * seconds)) : 0.0;
    }
    Choices choices(const Material& m) const override {
        Choices c;
        c.seconds = lengthsUpTo(m.footageSeconds() * 0.6, {30, 45, 60, 90});
        c.paces = {Pace::Calm, Pace::Steady, Pace::Lively};
        c.orders = {Order::AsSaid, Order::StrongestFirst};
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override { return storyPlan(m, s, seed); }
};

class Theme : public Recipe {
public:
    std::string id() const override { return "theme"; }
    std::string name() const override { return "A theme"; }
    Kind kind() const override { return Kind::Theme; }
    // (the shot descriptions, or the visual index with its model: either will do)
    unsigned needs() const override { return NeedShots; }
    double suits(const Material& m) const override {
        for (Id id : m.footage())
            if (const MediaItem* mi = m.p().findMedia(id); mi && (!mi->shots.empty() || mi->visual)) return 0.8;
        return 0;
    }
    Choices choices(const Material& m) const override {
        Choices c;
        c.seconds = lengthsUpTo(m.footageSeconds() * 0.5, {15, 30, 45});
        c.paces = {Pace::Calm, Pace::Steady, Pace::Lively};
        c.orders = {Order::AsShot};
        c.subjects = themeWords(m.p(), m.footage());
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override {
        std::vector<float> query;
        bool indexed = false;
        for (Id id : m.footage())
            if (const MediaItem* mi = m.p().findMedia(id); mi && mi->visual && !mi->visual->samples.empty()) indexed = true;
        if (indexed && !s.subject.empty() && visualSearchAvailable()) query = textQuery(s.subject);
        return themePlan(m, s, seed, query);
    }
};

class Vertical : public Recipe {
public:
    std::string id() const override { return "vertical"; }
    std::string name() const override { return "Vertical short"; }
    Kind kind() const override { return Kind::Vertical; }
    unsigned needs() const override { return NeedTranscript; }
    double suits(const Material& m) const override { return spokenFootage(m).empty() ? 0.0 : 0.7; }
    Choices choices(const Material& m) const override {
        Choices c;
        c.seconds = lengthsUpTo(m.footageSeconds() * 0.8, {30, 45, 60});
        c.shapes = {Shape::Vertical};
        return c;
    }
    Outcome make(const Material& m, const Settings& s, uint64_t seed) const override { return verticalPlan(m, s, seed, true); }
};

}  // namespace

void addWholeCutRecipes(RecipeList& list) {
    list.push_back(std::make_shared<BestMoments>());
    list.push_back(std::make_shared<MusicCut>());
    list.push_back(std::make_shared<Story>());
    list.push_back(std::make_shared<Theme>());
    list.push_back(std::make_shared<Vertical>());
}

void shapeOf(Shape s, int& w, int& h) {
    switch (s) {
    case Shape::Vertical: w = 9, h = 16; return;
    case Shape::Square: w = 1, h = 1; return;
    case Shape::Widescreen: break;
    }
    w = h = 0;
}

// ---- Best moments --------------------------------------------------------------------------------------------------

Outcome bestMomentsPlan(const Material& m, const Settings& s, uint64_t seed) {
    Rng rng(seedOf("best-moments", s, seed));
    const std::vector<Id> footage = m.footage();
    std::vector<HighlightCurve> curves;
    bool videos = false;
    for (Id id : footage) {
        const MediaItem* mi = m.p().findMedia(id);
        if (!mi || mi->kind != MediaKind::Video || !(mi->duration > 0)) continue;
        videos = true;
        const MediaAnalysis* a = m.analysisOf(id);
        if (!a || a->liveliness.empty()) continue;
        HighlightCurve c{id, a->liveliness, mi->duration};
        const std::vector<double> weight = seededStretches(rng, c.score.size(), 6);  // (three-second stretches)
        for (size_t w = 0; w < c.score.size(); ++w) c.score[w] *= weight[w];
        curves.push_back(std::move(c));
    }
    if (!videos) return cannot("Best moments needs video clips");
    if (curves.empty()) return cannot("The liveliest moments of your clips are still being found");
    HighlightOptions o;
    o.seconds = s.seconds;
    switch (s.pace) {
    case Pace::Calm: o.minLength = 4, o.maxLength = 8; break;
    case Pace::Steady: o.minLength = 2.5, o.maxLength = 6; break;
    case Pace::Lively: o.minLength = 1.5, o.maxLength = 3.5; break;
    }
    std::vector<Scored> v;
    for (const HighlightMoment& h : pickHighlights(m.p(), curves, o)) v.push_back({{h.media, h.in, h.out}, h.score, orderOf(footage, h.media)});
    if (v.empty()) return cannot("Nothing stands out: the footage is quiet and still throughout");
    keepWithin(v, limitOf(s));
    inOrderShot(v);
    if (s.order == Order::StrongestFirst) strongestFirst(v);
    return planOf(v, s, "The liveliest moments of your clips: the loudest and busiest bits");
}

// ---- Cut to the music ----------------------------------------------------------------------------------------------

BeatCuts beatCutPoints(const BeatGrid& g, double musicSeconds, double seconds, Pace pace) {
    BeatCuts out;
    if (g.beats.size() < 2 || !(g.tempo > 0) || !(musicSeconds > 0) || !(seconds > 0)) return out;
    const double beat = 60.0 / g.tempo;
    // How long a shot should stay: the pace's, a little longer for a long cut and shorter for a short one.
    const double want = shotSeconds(pace) * std::clamp(std::sqrt(seconds / 30.0), 0.8, 1.25);
    const double n = want / beat;  // beats a shot would last
    // (a bar of more than 16 beats is no bar: a grid read from a file is held to that, so the steps never overflow)
    const int perBar = std::clamp(g.beatsPerBar, 1, 16);
    std::vector<int> steps = {1, 2};
    for (int k = perBar, bars = 0; bars < 4; k *= 2, ++bars) steps.push_back(k);  // one, two, four and eight bars
    std::sort(steps.begin(), steps.end());
    steps.erase(std::unique(steps.begin(), steps.end()), steps.end());
    int step = 1;
    double bestMiss = 1e300;
    for (int c : steps) {
        const double miss = std::max(n / c, c / n);  // how many times too long or too short
        if (miss < bestMiss) bestMiss = miss, step = c;
    }
    out.bars = step >= perBar && step % perBar == 0 && step > 2 && !g.downbeats.empty();
    out.every = out.bars ? step / perBar : step;
    // The grid counted from the first bar: its downbeats, or the beats from the first downbeat on.
    std::vector<double> base;
    if (out.bars) {
        base = g.downbeats;
    } else {
        size_t from = 0;
        if (!g.downbeats.empty())
            from = size_t(std::lower_bound(g.beats.begin(), g.beats.end(), g.downbeats.front() - 1e-6) - g.beats.begin());
        base.assign(g.beats.begin() + long(std::min(from, g.beats.size())), g.beats.end());
    }
    const double spacing = step * beat;
    const double end = std::min(musicSeconds, seconds + std::min(0.5 * spacing, 0.1 * seconds));
    const double first = std::max(0.5, 0.5 * spacing);  // the opening shot is never a flash
    out.points.push_back(0);
    for (size_t j = 0; j < base.size(); j += size_t(out.every)) {
        if (base[j] > end + 1e-9) break;
        if (base[j] < first) continue;
        out.points.push_back(base[j]);
    }
    if (out.points.size() < 2) out.points.clear();
    return out;
}

Outcome musicCutPlan(const Material& m, const Settings& s, uint64_t seed) {
    const Project& p = m.p();
    if (!s.music) return cannot("Add a song to cut to");
    const std::vector<Id> songs = m.music();
    const MediaItem* song = p.findMedia(s.music);
    if (!song || std::find(songs.begin(), songs.end(), s.music) == songs.end()) return cannot("The music is not a song you added");
    const MediaAnalysis* a = m.analysisOf(s.music);
    if (!a || a->beats.empty()) return cannot("The beat of " + song->name + " is still being found");
    const BeatCuts cuts = beatCutPoints(a->beats, song->duration, s.seconds, s.pace);
    if (cuts.points.empty()) return cannot(song->name + " is too short or has no beat to cut to");
    const std::vector<Id> footage = m.footage();
    if (footage.empty()) return cannot("Cut to the music needs videos or photos");

    Rng rng(mixSeed("music-cut", s, seed));
    const double fps = fpsOf(m);
    // Each item's pieces used so far, and where the next is looked for.
    struct Source {
        const MediaItem* media = nullptr;
        const std::vector<double>* lively = nullptr;
        std::vector<double> weight;  // seededStretches over its liveliness
        std::vector<std::pair<double, double>> used;
        double cursor = 0;
    };
    std::vector<Source> sources;
    for (Id id : footage) {
        Source src;
        src.media = p.findMedia(id);
        if (const MediaAnalysis* fa = m.analysisOf(id); fa && !fa->liveliness.empty()) {
            src.lively = &fa->liveliness;
            src.weight = seededStretches(rng, fa->liveliness.size(), 6);
        }
        if (src.media->kind == MediaKind::Video) src.cursor = rng.unit() * std::max(0.0, src.media->duration * 0.5 - 2);
        sources.push_back(std::move(src));
    }
    constexpr double kGap = 0.25, kStep = 0.25;
    // A piece of `len` seconds of a source not overlapping its pieces before: its liveliest free stretch where the
    // liveliness is known (weighted by the seed's stretches), else the first free one from its cursor on. -1: none.
    auto take = [&](Source& src, double len) -> double {
        if (src.media->kind == MediaKind::Image) return 0;
        const double d = src.media->duration;
        if (len > d || !std::isfinite(d)) return -1;
        auto free = [&](double at) {
            return std::none_of(src.used.begin(), src.used.end(), [&](const auto& u) { return at < u.second + kGap && u.first < at + len + kGap; });
        };
        // Every kStep, but at most kMostPlaces places on a long recording (spaced wider), so an hour's take, or a length
        // a project file claims, costs no more than about eight minutes' worth.
        constexpr size_t kMostPlaces = 2000;
        const double step = std::max(kStep, (d - len) / double(kMostPlaces - 1));
        const size_t count = std::min(kMostPlaces, size_t((d - len) / step) + 1);
        double best = -1, bestScore = -1;
        for (size_t k = 0; k < count; ++k) {
            const double at = std::min(d - len, double(k) * step);
            if (!free(at)) continue;
            double score = 0;
            if (src.lively) {
                double acc = 0;
                size_t n = 0;
                for (size_t w = size_t(at / kLivelinessStep); w < src.lively->size() && double(w) * kLivelinessStep < at + len; ++w, ++n)
                    acc += (*src.lively)[w] * src.weight[w];
                score = n ? acc / double(n) : 0;
            } else {
                // From the cursor on, then from the start: the nearer after the cursor, the better.
                const double ahead = at >= src.cursor ? at - src.cursor : at - src.cursor + d;
                score = d - ahead;
            }
            if (score > bestScore) bestScore = score, best = at;
        }
        if (best >= 0) {
            src.used.push_back({best, best + len});
            src.cursor = best + len + kGap;
        }
        return best;
    };

    std::vector<Scored> v;
    size_t next = 0;
    for (size_t k = 0; k + 1 < cuts.points.size(); ++k) {
        const FrameTime a0 = FrameTime(std::llround(cuts.points[k] * fps)), a1 = FrameTime(std::llround(cuts.points[k + 1] * fps));
        if (a1 <= a0) continue;
        const double len = double(a1 - a0) / fps;
        bool placed = false;
        for (size_t tries = 0; tries < sources.size() && !placed; ++tries) {
            Source& src = sources[(next + tries) % sources.size()];
            const double at = take(src, len);
            if (at < 0) continue;
            // In on a whole frame of the cut, so the piece is placed exactly `len` long and the next cut stays on its beat.
            const double in = std::floor(at * fps) / fps;
            v.push_back({{src.media->id, in, in + len}, 0, 0});
            next = (next + tries + 1) % sources.size();
            placed = true;
        }
        if (!placed) break;  // the footage is used up: the cut ends on the beat it has reached
    }
    if (v.empty()) return cannot("The clips are too short to cut to this music");
    Outcome o = planOf(v, s, "Cut on the beat of " + song->name);
    o.plan.polish.music = s.music;
    return o;
}

// ---- The story from what is said -----------------------------------------------------------------------------------

Outcome storyPlan(const Material& m, const Settings& s, uint64_t seed) {
    const std::vector<Id> spoken = spokenFootage(m);
    if (spoken.empty()) return cannot("Transcribe your clips first: this idea is made from what is said in them");
    ShortsOptions o;
    o.count = 1000;
    o.minSeconds = 1.5;
    o.maxSeconds = shotSeconds(s.pace) * 3;
    o.liveliness = false;
    std::string err;
    const std::vector<ShortMoment> found = findShorts(m.p(), spoken, o, {}, nullptr, &err);
    if (found.empty()) return cannot(err.empty() ? "Nothing said is clear enough for a story" : err);
    Rng rng(seedOf("story", s, seed));
    const double limit = limitOf(s), enough = s.seconds * 0.95;
    std::vector<Scored> v;
    std::vector<const ShortMoment*> passed;
    double t = 0;
    auto add = [&](const ShortMoment& c) {
        if (t + (c.out - c.in) > limit) return;
        v.push_back({{c.media, c.in, c.out}, c.score, orderOf(spoken, c.media)});
        t += c.out - c.in;
    };
    // The clearest first; a seeded one in three passed over (and taken later only if the story is still short).
    for (const ShortMoment& c : found) {
        if (t >= enough) break;
        if (rng.below(3) == 0) passed.push_back(&c);
        else add(c);
    }
    for (const ShortMoment* c : passed) {
        if (t >= s.seconds * 0.8) break;
        add(*c);
    }
    if (v.empty()) return cannot("Nothing said fits in " + std::to_string(std::llround(s.seconds)) + " seconds");
    inOrderShot(v);  // as it was said
    if (s.order == Order::StrongestFirst) strongestFirst(v);
    return planOf(v, s, "The clearest things said in your clips, in the order they were said");
}

// ---- A theme -------------------------------------------------------------------------------------------------------

std::vector<std::string> themeWords(const Project& p, const std::vector<Id>& footage, size_t max) {
    std::map<std::string, size_t> count;
    std::map<std::string, std::string> shown;  // a stem's shortest word as written
    std::vector<std::string> firstSeen;
    for (Id id : footage) {
        const MediaItem* mi = p.findMedia(id);
        if (!mi) continue;
        for (const ShotDescription& d : mi->shots) {
            std::set<std::string> once;
            for (const std::string& k : wordKeys(d.text)) {
                if (isStopWord(k) || k.size() < 3) continue;
                const std::string stem = stemOf(k);
                if (!once.insert(stem).second) continue;
                if (!shown.count(stem)) firstSeen.push_back(stem);
                if (!shown.count(stem) || k.size() < shown[stem].size()) shown[stem] = k;  // ("dog" rather than "dogs")
                ++count[stem];
            }
        }
    }
    std::vector<std::string> order = firstSeen;
    std::stable_sort(order.begin(), order.end(), [&](const std::string& a, const std::string& b) { return count[a] > count[b]; });
    std::vector<std::string> out;
    for (const std::string& stem : order) {
        if (out.size() >= max || count[stem] < 2) break;
        out.push_back(shown[stem]);
    }
    return out;
}

Outcome themePlan(const Material& m, const Settings& s, uint64_t seed, const std::vector<float>& query) {
    const Project& p = m.p();
    const std::set<std::string> keys = keysOf(s.subject);
    if (keys.empty()) return cannot("Say what the theme is about");
    const std::vector<Id> footage = m.footage();
    bool described = false, indexed = false;
    for (Id id : footage) {
        const MediaItem* mi = p.findMedia(id);
        described = described || !mi->shots.empty();
        indexed = indexed || (mi->visual && !mi->visual->samples.empty());
    }
    const bool look = indexed && !query.empty();
    if (!described && !look)
        return cannot(indexed ? "The visual search model is needed to find a theme in your clips"
                              : "Your shots need describing (or a visual index) before a theme can be found");
    struct Stretch {
        size_t order;
        Id media;
        double in, out, score;
    };
    std::vector<Stretch> found;
    // Shots whose description has the theme's words (all of them, or two in three of a longer theme).
    const size_t need = keys.size() <= 2 ? keys.size() : (keys.size() * 2 + 2) / 3;
    for (size_t i = 0; i < footage.size(); ++i) {
        const MediaItem* mi = p.findMedia(footage[i]);
        for (const ShotDescription& d : mi->shots) {
            const std::set<std::string> words = keysOf(d.text);
            size_t hits = 0;
            for (const std::string& k : keys) hits += words.count(k);
            if (hits >= need && d.end > d.start) found.push_back({i, mi->id, d.start, d.end, double(hits) / double(keys.size())});
        }
    }
    // Stretches whose look is near the theme's words: samples within a little of the best match anywhere (and not a
    // poor match even then), each run of them one stretch.
    if (look) {
        float best = -1;
        for (Id id : footage)
            if (const MediaItem* mi = p.findMedia(id); mi->visual)
                for (size_t k = 0; k < mi->visual->samples.size(); ++k) best = std::max(best, mi->visual->similarity(k, query));
        const float floor = std::max(0.25f, best - 0.04f);
        for (size_t i = 0; i < footage.size(); ++i) {
            const MediaItem* mi = p.findMedia(footage[i]);
            if (!mi->visual) continue;
            const VisualIndex& vi = *mi->visual;
            const double half = vi.span > 0 ? vi.span / 2 : (vi.step > 0 ? vi.step / 2 : 0.5);
            for (size_t k = 0; k < vi.samples.size();) {
                float peak = vi.similarity(k, query);
                if (peak < floor) {
                    ++k;
                    continue;
                }
                const size_t from = k;
                while (k + 1 < vi.samples.size() && vi.similarity(k + 1, query) >= floor) peak = std::max(peak, vi.similarity(++k, query));
                double in = std::max(0.0, vi.samples[from].time - half), out = vi.samples[k].time + half;
                if (mi->duration > 0) out = std::min(out, mi->duration);
                if (out > in) found.push_back({i, mi->id, in, out, best > 0 ? double(peak / best) : 0.0});
                ++k;
            }
        }
    }
    if (found.empty()) return cannot("Nothing in your clips matches \"" + s.subject + "\"");
    // Overlapping stretches of one item become one.
    std::stable_sort(found.begin(), found.end(), [](const Stretch& a, const Stretch& b) { return a.order != b.order ? a.order < b.order : a.in < b.in; });
    std::vector<Stretch> merged;
    for (const Stretch& x : found) {
        if (!merged.empty() && merged.back().media == x.media && x.in <= merged.back().out) {
            merged.back().out = std::max(merged.back().out, x.out);
            merged.back().score = std::max(merged.back().score, x.score);
        } else {
            merged.push_back(x);
        }
    }
    Rng rng(mixSeed("theme", s, seed));
    const double longest = shotSeconds(s.pace) * 1.5, shortest = 1.0;
    std::vector<Scored> v;
    for (const Stretch& x : merged) {
        const MediaItem* mi = p.findMedia(x.media);
        const double d = mi->kind == MediaKind::Image ? 0 : mi->duration;
        double in = x.in, out = x.out;
        if (mi->kind == MediaKind::Image) in = 0, out = shotSeconds(s.pace);
        if (out - in > longest) {
            in += rng.unit() * (out - in - longest);  // a seeded part of a long shot
            out = in + longest;
        } else if (out - in < shortest) {
            if (d > 0 && d < shortest) continue;
            const double mid = (in + out) / 2;
            in = std::max(0.0, mid - shortest / 2);
            out = in + shortest;
            if (d > 0 && out > d) out = d, in = d - shortest;
        }
        v.push_back({{x.media, in, out}, x.score + 0.5 * rng.unit(), x.order});  // (which are left out when too many: seeded)
    }
    if (v.empty()) return cannot("Nothing in your clips matches \"" + s.subject + "\" for long enough");
    keepWithin(v, limitOf(s));
    inOrderShot(v);  // the order shot, whatever the order setting
    Outcome o = planOf(v, s, "Every shot of " + s.subject + ", in the order shot");
    std::string title = s.subject;
    if (!title.empty() && title[0] >= 'a' && title[0] <= 'z') title[0] = char(title[0] - 'a' + 'A');
    o.plan.title = templateTitle(title, planSeconds(p, o.plan));
    return o;
}

// ---- Vertical short ------------------------------------------------------------------------------------------------

Outcome verticalPlan(const Material& m, const Settings& s, uint64_t seed, bool frame) {
    const Project& p = m.p();
    const std::vector<Id> spoken = spokenFootage(m);
    if (spoken.empty()) return cannot("Transcribe your clips first: a vertical short is made from what is said");
    ShortsOptions o;
    o.count = 6;
    o.maxSeconds = s.seconds;
    o.minSeconds = std::min(o.maxSeconds, std::max(8.0, s.seconds * 0.5));
    o.liveliness = false;
    std::string err;
    std::vector<ShortMoment> found = findShorts(p, spoken, o, {}, nullptr, &err);
    if (found.empty()) {
        o.minSeconds = std::min(o.maxSeconds, 3.0);
        found = findShorts(p, spoken, o, {}, nullptr, &err);
    }
    if (found.empty()) return cannot(err.empty() ? "Nothing said fits a vertical short" : err);
    Rng rng(mixSeed("vertical", s, seed));
    std::vector<double> weights = {6, 5, 4, 3, 2, 1};  // the strongest most often
    weights.resize(found.size());
    const ShortMoment& pick = found[size_t(std::max(0, rng.weighted(weights)))];
    const MediaItem* mi = p.findMedia(pick.media);

    // What is said in it, without its fillers and with its long pauses shortened (as render/Shorts builds one).
    std::vector<TranscriptWord> words;
    for (const TranscriptSegment& seg : mi->transcript->segments)
        for (const TranscriptWord& w : seg.words)
            if (w.start >= pick.in - 1e-6 && w.end <= pick.out + 1e-6) words.push_back(w);
    FillerOptions fo;
    fo.language = mi->transcript->language;
    std::vector<FrameRange> cuts = fillerWordRanges(words, 1000, fo);  // (in milliseconds of the media)
    for (const FrameRange& r : pauseRanges(words, 1000, 0.5, 0.25)) cuts.push_back(r);
    std::sort(cuts.begin(), cuts.end());
    std::vector<std::pair<double, double>> pieces;
    double at = pick.in;
    for (const FrameRange& r : cuts) {
        const double a = double(r.first) / 1000, b = double(r.second) / 1000;
        if (b <= at) continue;
        if (a > at) pieces.push_back({at, std::min(a, pick.out)});
        at = std::max(at, b);
        if (at >= pick.out) break;
    }
    if (at < pick.out) pieces.push_back({at, pick.out});
    std::vector<Scored> v;
    for (const auto& [a, b] : pieces)
        if (b - a >= 0.1) v.push_back({{pick.media, a, b}, pick.score, 0});
    if (v.empty()) return cannot("Nothing said fits a vertical short");
    if (frame)
        for (Scored& x : v) {
            if (m.cancelled()) return cannot("Cancelled");
            for (const SubjectPoint& q : subjectPath(mi->path, x.m.in, x.m.out, m.cancel)) x.m.subject.push_back({q.t, q.x, q.y});
        }
    Settings tall = s;
    tall.shape = Shape::Vertical;
    Outcome out = planOf(v, tall, "The strongest stretch of what is said, framed for a phone, with captions");
    out.plan.polish.captions = "creator_pop";
    return out;
}

}  // namespace montage::ideas
