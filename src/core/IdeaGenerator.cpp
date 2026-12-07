#include "IdeaGenerator.h"

#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSettings>
#include <algorithm>
#include <cmath>

#include "StoredAnalysis.h"

namespace montage::ideas {

namespace {

// A media item as preferences remember it across projects: a hash of its file (cleaned), or of its name when it has
// none, never the path itself (the user's settings need not list their footage).
std::string hashedKey(const std::string& text) {
    const QByteArray h = QCryptographicHash::hash(QByteArray("montage-idea-preference 1\n") + QByteArray::fromStdString(text), QCryptographicHash::Sha256);
    return "h:" + h.toHex().left(32).toStdString();
}

bool isHashedKey(const QString& k) {
    static const QRegularExpression form(QStringLiteral("^h:[0-9a-f]{32}$"));
    return form.match(k).hasMatch();
}

std::string fileKey(const Project& p, Id id) {
    const MediaItem* m = p.findMedia(id);
    if (!m) return {};
    const std::string what = !m->path.empty() ? QDir::cleanPath(QString::fromStdString(m->path)).toStdString() : m->name;
    return what.empty() ? std::string() : hashedKey(what);
}

// The most files the preferences remember for each reason; past it, those named least often are let go (one in `keep`,
// just named again, only when the rest are gone: one idea of more files than that keeps that many of its own).
constexpr size_t kMostFiles = 64;

void prune(std::map<std::string, int>& files, const std::set<std::string>& keep = {}) {
    while (files.size() > kMostFiles) {
        auto least = files.end(), leastKept = files.end();
        for (auto it = files.begin(); it != files.end(); ++it) {
            auto& which = keep.count(it->first) ? leastKept : least;
            if (which == files.end() || it->second < which->second) which = it;
        }
        files.erase(least != files.end() ? least : leastKept);
    }
}

// The target sequence of the material.
const Sequence* targetSequence(const Material& m) {
    return m.p().findSequence(m.sequence ? m.sequence : m.p().activeSequence);
}

bool hasCut(const Material& m) {
    const Sequence* s = targetSequence(m);
    if (!s) return false;
    for (const Track& t : s->videoTracks)
        if (!t.clips.empty()) return true;
    for (const Track& t : s->audioTracks)
        if (!t.clips.empty()) return true;
    return false;
}

// Whether what the recipe needs is there (in some of the footage) for it to be worth trying.
bool needsMet(const Material& m, unsigned needs) {
    const std::vector<Id> footage = m.footage();
    auto anyFootage = [&](auto pred) {
        return std::any_of(footage.begin(), footage.end(), [&](Id id) { return pred(*m.p().findMedia(id), m.analysisOf(id)); });
    };
    if ((needs & NeedLiveliness) && !anyFootage([](const MediaItem&, const MediaAnalysis* a) { return a && !a->liveliness.empty(); })) return false;
    if ((needs & NeedSceneCuts) && !anyFootage([](const MediaItem&, const MediaAnalysis* a) { return a && (a->analysed || !a->sceneCuts.empty()); }))
        return false;
    if (needs & NeedBeats) {
        const std::vector<Id> music = m.music();
        if (std::none_of(music.begin(), music.end(), [&](Id id) {
                const MediaAnalysis* a = m.analysisOf(id);
                return a && !a->beats.empty();
            }))
            return false;
    }
    if ((needs & NeedTranscript) && !anyFootage([](const MediaItem& mi, const MediaAnalysis*) { return mi.transcript && !mi.transcript->empty(); }))
        return false;
    if ((needs & NeedShots) && !anyFootage([](const MediaItem& mi, const MediaAnalysis*) { return !mi.shots.empty(); })) return false;
    if ((needs & NeedVisualIndex) && !anyFootage([](const MediaItem& mi, const MediaAnalysis*) { return bool(mi.visual); })) return false;
    if ((needs & NeedCut) && !hasCut(m)) return false;
    return true;
}

std::string polishKey(const std::string& recipe, const std::string& fingerprint) {
    const QByteArray text = QByteArray("montage-polish-idea 1\n") + QByteArray::fromStdString(recipe) + '\n' + QByteArray::fromStdString(fingerprint);
    return "sha256:" + QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex().toStdString();
}

// Whether two ideas are to be compared for overlap: two whole cuts, or two polishes from the same recipe (polishes
// share the cut's own moments, so only another of the same kind can be "the same").
bool comparable(const Idea& a, const Idea& b) {
    const bool pa = a.kind == Kind::Polish, pb = b.kind == Kind::Polish;
    if (pa != pb) return false;
    return !pa || a.recipe == b.recipe;
}

template <class T>
void pushCapped(std::vector<T>& v, T x, size_t cap) {
    v.push_back(x);
    if (v.size() > cap) v.erase(v.begin(), v.begin() + long(v.size() - cap));
}

const char* const kPrefsKey = "ideas/preferences";

QSettings userSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Montage"), QStringLiteral("Montage"));
}

}  // namespace

Material materialOf(const Project& p, Id sequence) {
    Material m;
    m.project = &p;
    m.sequence = sequence;
    // What background analysis stored with each media item (core/StoredAnalysis).
    for (const MediaItem& mi : p.media) {
        if (!mi.analysis) continue;
        const StoredAnalysis& s = *mi.analysis;
        MediaAnalysis a;
        a.liveliness = livelinessCurve(s);
        a.sceneCuts = s.cuts;
        if (s.has(AnalysisKind::Beats)) {
            a.beats.tempo = s.tempo;
            a.beats.beats = s.beats;
            a.beats.downbeats = s.downbeats;
            a.beats.beatsPerBar = s.beatsPerBar;
            a.beats.duration = s.beatsDuration;
        }
        a.loudness = s.lufs;
        a.analysed = !s.done.empty();
        m.analysis[mi.id] = std::move(a);
    }
    return m;
}

// ---- Traits --------------------------------------------------------------------------------------------------------

Traits traitsOf(const Material& m) {
    Traits t;
    const std::vector<Id> footage = m.footage();
    t.clips = int(footage.size());
    double total = 0, spoken = 0;
    int shortOnes = 0;
    for (Id id : footage) {
        const MediaItem& mi = *m.p().findMedia(id);
        const double len = mi.kind == MediaKind::Image ? 5 : mi.duration;
        total += len;
        if (len < 20) ++shortOnes;
        if (mi.transcript)
            for (const TranscriptSegment& s : mi.transcript->segments) spoken += std::clamp(s.end, 0.0, len) - std::clamp(s.start, 0.0, len);
    }
    t.talking = total > 0 ? std::clamp(spoken / total, 0.0, 1.0) : 0;
    t.music = !m.music().empty();
    t.manyShort = t.clips >= 6 && shortOnes * 2 > t.clips;
    t.cut = hasCut(m);
    return t;
}

double kindWeight(Kind k, const Traits& t) {
    const bool talking = t.talking >= 0.3;
    switch (k) {
    case Kind::Moments: return t.manyShort ? 2.5 : 1;
    case Kind::Theme: return t.manyShort ? 2 : 0.6;
    case Kind::Music: return t.music ? (t.manyShort ? 3 : 2) : 0;
    case Kind::Story: return talking ? 3 : t.talking > 0 ? 0.4 : 0;
    case Kind::Vertical: return talking ? 1.2 : 0.4;
    case Kind::Polish: return t.cut ? 1 : 0;
    }
    return 1;
}

// ---- Preferences ---------------------------------------------------------------------------------------------------

IdeaPreferences IdeaPreferences::load() {
    const QString text = userSettings().value(QString::fromLatin1(kPrefsKey)).toString();
    if (text.isEmpty()) return {};
    return fromJson(QJsonDocument::fromJson(text.toUtf8()).object());
}

void IdeaPreferences::save() const {
    QSettings s = userSettings();
    if (empty()) s.remove(QString::fromLatin1(kPrefsKey));
    else s.setValue(QString::fromLatin1(kPrefsKey), QString::fromUtf8(QJsonDocument(toJson()).toJson(QJsonDocument::Compact)));
}

void IdeaPreferences::forget() { userSettings().remove(QString::fromLatin1(kPrefsKey)); }

void IdeaPreferences::learnDismissed(const Idea& idea, unsigned reasons, const Project& p) {
    double& score = recipe_[idea.recipe];
    if (reasons == ReasonNone) score -= 0.1;
    if (reasons & TooLong) pushCapped(tooLong_, idea.seconds, 32);
    if (reasons & WrongMusic) {
        musicScore_ = std::max(musicScore_ - 1, -6);
        const Id music = idea.plan.polish.music ? idea.plan.polish.music : idea.settings.music;
        if (music)
            if (const std::string k = fileKey(p, music); !k.empty()) {
                musicFiles_[k] = std::min(musicFiles_[k] + 1, 8);
                prune(musicFiles_, {k});
            }
    }
    if (reasons & Boring) {
        score -= 0.5;
        lively_ = std::min(lively_ + 1, 5);
    }
    if (reasons & WrongPeople) {
        std::set<std::string> seen;
        for (const proposal::Moment& m : idea.plan.moments)
            if (const std::string k = fileKey(p, m.media); !k.empty() && seen.insert(k).second) people_[k] = std::min(people_[k] + 1, 8);
        prune(people_, seen);
    }
    score = std::clamp(score, -6.0, 8.0);
    if (score == 0) recipe_.erase(idea.recipe);
}

void IdeaPreferences::learnUsed(const Idea& idea, const Project& p) {
    double& score = recipe_[idea.recipe];
    score = std::clamp(score + 1, -6.0, 8.0);
    if (score == 0) recipe_.erase(idea.recipe);
    if (idea.kind != Kind::Polish) {
        pushCapped(usedLengths_, idea.seconds, 32);
        // Something this long was wanted after all.
        std::erase_if(tooLong_, [&](double t) { return t <= idea.seconds; });
    }
    if (idea.settings.pace == Pace::Lively) lively_ = std::min(lively_ + 1, 5);
    else if (idea.settings.pace == Pace::Calm) lively_ = std::max(lively_ - 1, -5);
    const Id music = idea.plan.polish.music ? idea.plan.polish.music : idea.settings.music;
    if (music) {
        musicScore_ = std::min(musicScore_ + 1, 6);
        if (const auto it = musicFiles_.find(fileKey(p, music)); it != musicFiles_.end() && --it->second <= 0) musicFiles_.erase(it);
    }
    for (const proposal::Moment& m : idea.plan.moments)
        if (const auto it = people_.find(fileKey(p, m.media)); it != people_.end() && --it->second <= 0) people_.erase(it);
}

double IdeaPreferences::recipeWeight(const std::string& recipe) const {
    const auto it = recipe_.find(recipe);
    const double s = it == recipe_.end() ? 0 : it->second;
    return s >= 0 ? 1 + 0.25 * s : 1 / (1 + 0.5 * -s);
}

double IdeaPreferences::lengthWeight(double seconds) const {
    double w = 1;
    // Each length called too long makes that length and longer ones much less likely.
    for (double t : tooLong_)
        if (seconds >= t * 0.95) w *= 0.25;
    double boost = 1;
    for (double u : usedLengths_)
        if (std::abs(seconds - u) <= 0.25 * u) boost = std::min(boost * 1.5, 4.0);
    return std::max(w * boost, 1e-4);
}

double IdeaPreferences::paceWeight(Pace pace) const {
    const double l = lively_;
    const double toLively = l >= 0 ? 1 + 0.4 * l : 1 / (1 + 0.4 * -l);
    if (pace == Pace::Lively) return toLively;
    if (pace == Pace::Calm) return 1 / toLively;
    return 1;
}

double IdeaPreferences::musicWeight(const Project& p, Id music) const {
    const double s = musicScore_;
    if (!music) return s < 0 ? 1 + 0.3 * -s : 1;
    double w = s >= 0 ? 1 + 0.3 * s : 1 / (1 + 0.3 * -s);
    if (const auto it = musicFiles_.find(fileKey(p, music)); it != musicFiles_.end()) w /= 1 + 2.0 * it->second;
    return w;
}

double IdeaPreferences::ideaWeight(const Project& p, const proposal::EditPlan& plan) const {
    if (people_.empty() || plan.moments.empty()) return 1;
    double total = 0, flagged = 0;
    for (const proposal::Moment& m : plan.moments) {
        const double len = std::max(0.0, m.out - m.in);
        total += len;
        if (const auto it = people_.find(fileKey(p, m.media)); it != people_.end()) flagged += len * it->second;
    }
    return total > 0 ? 1 / (1 + flagged / total) : 1;
}

bool IdeaPreferences::empty() const {
    return recipe_.empty() && tooLong_.empty() && usedLengths_.empty() && lively_ == 0 && musicScore_ == 0 && musicFiles_.empty() && people_.empty();
}

QJsonObject IdeaPreferences::toJson() const {
    QJsonObject recipes, music, people;
    for (const auto& [k, v] : recipe_) recipes[QString::fromStdString(k)] = v;
    for (const auto& [k, v] : musicFiles_) music[QString::fromStdString(k)] = v;
    for (const auto& [k, v] : people_) people[QString::fromStdString(k)] = v;
    QJsonArray tooLong, used;
    for (double x : tooLong_) tooLong.append(x);
    for (double x : usedLengths_) used.append(x);
    return QJsonObject{{"version", 1},      {"recipes", recipes}, {"too_long", tooLong}, {"used_lengths", used},
                       {"lively", lively_}, {"music", musicScore_}, {"music_files", music}, {"people", people}};
}

IdeaPreferences IdeaPreferences::fromJson(const QJsonObject& o) {
    IdeaPreferences p;
    const QJsonObject recipes = o.value("recipes").toObject(), music = o.value("music_files").toObject(), people = o.value("people").toObject();
    for (auto it = recipes.begin(); it != recipes.end() && p.recipe_.size() < kMostFiles; ++it)
        if (const double v = it.value().toDouble(); std::isfinite(v) && v != 0) p.recipe_[it.key().toStdString()] = std::clamp(v, -6.0, 8.0);
    // (a file named by its path, as earlier versions kept it, is hashed now and saved so from then on)
    auto files = [](const QJsonObject& o, std::map<std::string, int>& out) {
        for (auto it = o.begin(); it != o.end(); ++it)
            if (const int v = it.value().toInt(); v > 0 && !it.key().isEmpty()) {
                int& n = out[isHashedKey(it.key()) ? it.key().toStdString() : hashedKey(it.key().toStdString())];
                n = std::min(std::max(n, v), 8);
            }
        prune(out);
    };
    files(music, p.musicFiles_);
    files(people, p.people_);
    for (const QJsonValue& v : o.value("too_long").toArray())
        if (v.toDouble() > 0) pushCapped(p.tooLong_, v.toDouble(), 32);
    for (const QJsonValue& v : o.value("used_lengths").toArray())
        if (v.toDouble() > 0) pushCapped(p.usedLengths_, v.toDouble(), 32);
    p.lively_ = std::clamp(o.value("lively").toInt(), -5, 5);
    p.musicScore_ = std::clamp(o.value("music").toInt(), -6, 6);
    return p;
}

// ---- The generator -------------------------------------------------------------------------------------------------

IdeaGenerator::IdeaGenerator(RecipeList recipes, uint64_t seed) : recipes_(std::move(recipes)), rng_(hash64("montage-ideas") ^ seed) {}

void IdeaGenerator::setPreferences(const IdeaPreferences& prefs, bool persist) {
    prefs_ = prefs;
    persist_ = persist;
}

void IdeaGenerator::setThemeSource(std::function<std::vector<std::string>(const Material&, uint64_t, int)> source) { themes_ = std::move(source); }

const Recipe* IdeaGenerator::recipeById(const std::string& id) const {
    for (const auto& r : recipes_)
        if (r->id() == id) return r.get();
    return nullptr;
}

double IdeaGenerator::overlap(const proposal::EditPlan& a, const proposal::EditPlan& b) {
    // Each plan's source time as merged stretches per media item.
    using Spans = std::map<Id, std::vector<std::pair<double, double>>>;
    auto spansOf = [](const proposal::EditPlan& plan) {
        Spans s;
        for (const proposal::Moment& m : plan.moments)
            if (m.out > m.in) s[m.media].push_back({m.in, m.out});
        for (auto& [id, list] : s) {
            std::sort(list.begin(), list.end());
            std::vector<std::pair<double, double>> merged;
            for (const auto& r : list) {
                if (!merged.empty() && r.first <= merged.back().second) merged.back().second = std::max(merged.back().second, r.second);
                else merged.push_back(r);
            }
            list = std::move(merged);
        }
        return s;
    };
    auto length = [](const Spans& s) {
        double t = 0;
        for (const auto& [id, list] : s)
            for (const auto& r : list) t += r.second - r.first;
        return t;
    };
    const Spans sa = spansOf(a), sb = spansOf(b);
    double common = 0;
    for (const auto& [id, la] : sa) {
        const auto it = sb.find(id);
        if (it == sb.end()) continue;
        size_t i = 0, j = 0;
        const auto& lb = it->second;
        while (i < la.size() && j < lb.size()) {
            const double lo = std::max(la[i].first, lb[j].first), hi = std::min(la[i].second, lb[j].second);
            if (hi > lo) common += hi - lo;
            (la[i].second < lb[j].second) ? ++i : ++j;
        }
    }
    const double all = length(sa) + length(sb) - common;
    return all > 0 ? common / all : 0;
}

std::optional<Idea> IdeaGenerator::attempt(const Material& m, const Recipe& r, const Settings& s, uint64_t seed) const {
    Outcome o = run(r, m, s, seed);
    if (!o.ok()) return std::nullopt;
    Idea idea;
    idea.recipe = r.id();
    idea.recipeName = r.name();
    idea.kind = r.kind();
    idea.settings = s;
    idea.seed = seed;
    idea.fingerprint = proposal::fingerprint(m.p(), o.plan);
    idea.key = idea.kind == Kind::Polish ? polishKey(idea.recipe, idea.fingerprint) : idea.fingerprint;
    idea.seconds = planSeconds(m.p(), o.plan);
    idea.why = std::move(o.why);
    idea.plan = std::move(o.plan);
    return idea;
}

bool IdeaGenerator::fresh(const Idea& idea, const std::vector<Idea>& onScreen, const std::set<std::string>& dismissed) const {
    if (dismissed.count(idea.key) || offered_.count(idea.key)) return false;
    for (const Idea& o : onScreen) {
        if (o.key == idea.key) return false;
        if (comparable(o, idea) && overlap(o.plan, idea.plan) > kMaxOverlap) return false;
    }
    for (const Idea& d : dismissedIdeas_)
        if (comparable(d, idea) && overlap(d.plan, idea.plan) > kMaxOverlap) return false;
    return true;
}

Settings IdeaGenerator::pickSettings(const Material& m, const Recipe& r, const Choices& c, bool wide) {
    Settings s;
    (void)r;
    // Length: the recipe's own choices, and when widening others round them; preferences tilt which.
    std::vector<double> lengths = c.seconds;
    if (wide && !lengths.empty()) {
        const double most = std::max(10.0, m.footageSeconds());
        for (double x : c.seconds)
            for (double f : {0.5, 0.75, 1.5, 2.0}) {
                const double y = double(std::llround(x * f));
                if (y >= 5 && y <= most && std::find(lengths.begin(), lengths.end(), y) == lengths.end()) lengths.push_back(y);
            }
    }
    if (!lengths.empty()) {
        std::vector<double> w;
        for (double x : lengths) w.push_back(prefs_.lengthWeight(x));
        s.seconds = lengths[size_t(std::max(0, rng_.weighted(w)))];
    }
    // The first shape and order a recipe lists are its usual ones; widening gives the others an equal chance.
    auto pickFirstMostly = [&](const auto& list) {
        std::vector<double> w(list.size(), 1.0);
        if (!wide && !w.empty()) w[0] = 3;
        return list[size_t(std::max(0, rng_.weighted(w)))];
    };
    if (!c.shapes.empty()) s.shape = pickFirstMostly(c.shapes);
    if (!c.orders.empty()) s.order = pickFirstMostly(c.orders);
    if (!c.paces.empty()) {
        std::vector<double> w;
        for (Pace p : c.paces) w.push_back(prefs_.paceWeight(p));
        s.pace = c.paces[size_t(std::max(0, rng_.weighted(w)))];
    }
    if (!c.music.empty()) {
        std::vector<double> w;
        for (Id id : c.music) w.push_back(prefs_.musicWeight(m.p(), id));
        s.music = c.music[size_t(std::max(0, rng_.weighted(w)))];
    }
    std::vector<std::string> subjects = c.subjects;
    if (wide && r.kind() == Kind::Theme)
        for (const std::string& t : extraThemes_)
            if (std::find(subjects.begin(), subjects.end(), t) == subjects.end()) subjects.push_back(t);
    if (!subjects.empty()) s.subject = subjects[size_t(rng_.below(subjects.size()))];
    return s;
}

std::optional<Idea> IdeaGenerator::next(const Material& m, const std::vector<Idea>& onScreen) {
    widened_ = false;
    lastTries_ = 0;
    std::set<std::string> dismissedKeys;
    for (const proposal::Dismissed& d : proposal::dismissed()) dismissedKeys.insert(d.fingerprint);

    const Traits t = traitsOf(m);
    std::vector<const Recipe*> rs;
    std::vector<double> weights;
    std::vector<Choices> choices;
    for (const auto& r : recipes_) {
        if (!needsMet(m, r->needs())) continue;
        const double w = kindWeight(r->kind(), t) * std::clamp(r->suits(m), 0.0, 1.0) * prefs_.recipeWeight(r->id());
        if (!(w > 0)) continue;
        rs.push_back(r.get());
        weights.push_back(w);
        choices.push_back(r->choices(m));
    }
    if (rs.empty()) return std::nullopt;
    std::vector<int> cannot(rs.size(), 0);
    // The recipes whose plan the seed does not change, with the settings they have already run with in this call (run
    // again, they would make the same plan, or say again that they cannot).
    std::set<std::string> ranUnseeded;

    // Most of what is tried turned away: widen. Still nothing after all the tries: nothing new can be made (yet).
    constexpr int kNarrowTries = 24, kTries = 160;
    for (int attemptNo = 0; attemptNo < kTries; ++attemptNo) {
        if (m.cancelled()) return std::nullopt;
        const bool wide = attemptNo >= kNarrowTries;
        if (wide && !widened_) {
            widened_ = true;
            if (themes_)
                for (const std::string& theme : themes_(m, rng_.next(), 3))
                    if (!theme.empty() && std::find(extraThemes_.begin(), extraThemes_.end(), theme) == extraThemes_.end()) extraThemes_.push_back(theme);
        }
        const int i = rng_.weighted(weights);
        if (i < 0) break;
        const Settings s = pickSettings(m, *rs[size_t(i)], choices[size_t(i)], wide);
        const uint64_t seed = rng_.next();
        if (!rs[size_t(i)]->seeded() && !ranUnseeded.insert(rs[size_t(i)]->id() + '\n' + settingsKey(s)).second) {
            if (++cannot[size_t(i)] >= 6) weights[size_t(i)] = 0;  // (and when that is all it can be, it is left out)
            continue;
        }
        ++lastTries_;
        std::optional<Idea> idea = attempt(m, *rs[size_t(i)], s, seed);
        if (m.cancelled()) return std::nullopt;  // (a plan made while it was stopped is not one)
        if (!idea) {
            // A recipe that keeps saying it cannot run on this material is left out for the rest of this call.
            if (++cannot[size_t(i)] >= 6) weights[size_t(i)] = 0;
            continue;
        }
        cannot[size_t(i)] = 0;
        if (!fresh(*idea, onScreen, dismissedKeys)) continue;
        // Preferences re-rank: an idea mostly of footage called the wrong people is less likely to be kept now, but
        // never ruled out (once widened, it is kept like any other).
        if (!wide && rng_.unit() >= std::min(1.0, prefs_.ideaWeight(m.p(), idea->plan))) continue;
        offered_.insert(idea->key);
        return idea;
    }
    return std::nullopt;
}

std::vector<Idea> IdeaGenerator::first(const Material& m, int count) {
    std::vector<Idea> out;
    count = std::clamp(count, 0, kMaxOnScreen);
    while (int(out.size()) < count) {
        std::optional<Idea> idea = next(m, out);
        if (!idea) break;
        out.push_back(std::move(*idea));
    }
    return out;
}

std::optional<Idea> IdeaGenerator::adjusted(const Material& m, const Idea& from, const Settings& settings, const std::vector<Idea>& onScreen) {
    const Recipe* r = recipeById(from.recipe);
    if (!r) return std::nullopt;
    std::set<std::string> dismissedKeys;
    for (const proposal::Dismissed& d : proposal::dismissed()) dismissedKeys.insert(d.fingerprint);
    // The card being adjusted is the one replaced, so the new idea is not held against it.
    std::vector<Idea> others;
    for (const Idea& o : onScreen)
        if (o.key != from.key) others.push_back(o);
    lastTries_ = 0;
    widened_ = false;
    for (int attemptNo = 0; attemptNo < 40; ++attemptNo) {
        if (m.cancelled()) return std::nullopt;
        ++lastTries_;
        std::optional<Idea> idea = attempt(m, *r, settings, rng_.next());
        if (m.cancelled()) return std::nullopt;
        // (these settings do not run on this material; nor, for a recipe the seed does not change, make anything else)
        if (!r->seeded() && (!idea || !fresh(*idea, others, dismissedKeys))) break;
        if (!idea) {
            if (attemptNo >= 5) break;
            continue;
        }
        if (!fresh(*idea, others, dismissedKeys)) continue;
        offered_.insert(idea->key);
        return idea;
    }
    return std::nullopt;
}

void IdeaGenerator::adopt(const IdeaGenerator& ran) {
    rng_ = ran.rng_;
    offered_.insert(ran.offered_.begin(), ran.offered_.end());
    for (const std::string& t : ran.extraThemes_)
        if (std::find(extraThemes_.begin(), extraThemes_.end(), t) == extraThemes_.end()) extraThemes_.push_back(t);
    widened_ = ran.widened_;
    lastTries_ = ran.lastTries_;
}

std::optional<Idea> IdeaGenerator::remake(const Material& m, const std::string& recipe, const Settings& s, uint64_t seed) const {
    const Recipe* r = recipeById(recipe);
    if (!r) return std::nullopt;
    return attempt(m, *r, s, seed);
}

void IdeaGenerator::dismiss(const Material& m, const Idea& idea, unsigned reasons) {
    proposal::dismiss(idea.key, idea.plan.title);
    pushCapped(dismissedIdeas_, idea, kMostDismissedKept);
    prefs_.learnDismissed(idea, reasons, m.p());
    if (persist_) prefs_.save();
}

void IdeaGenerator::learnReasons(const Material& m, const Idea& idea, unsigned reasons) {
    if (reasons == ReasonNone) return;
    prefs_.learnDismissed(idea, reasons, m.p());
    if (persist_) prefs_.save();
}

void IdeaGenerator::used(const Material& m, const Idea& idea) {
    prefs_.learnUsed(idea, m.p());
    if (persist_) prefs_.save();
}

}  // namespace montage::ideas
