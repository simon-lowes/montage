#include "PolishRecipes.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QString>
#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/TranscriptEdit.h"
#include "media/AutoDuck.h"
#include "media/Decoder.h"
#include "media/MediaReader.h"
#include "media/Tracking.h"
#include "render/AutoMix.h"
#include "render/ClipAnalysis.h"
#include "render/MusicEdit.h"

namespace montage::polish {

namespace {

Step cannot(std::string why) {
    Step s;
    s.cannot = std::move(why);
    return s;
}

// "12 seconds", "1 second", "1.5 seconds".
std::string secondsText(double seconds) {
    const double r = std::round(seconds * 10) / 10;
    const std::string n = QString::number(r, 'f', std::fabs(r - std::round(r)) < 1e-9 ? 0 : 1).toStdString();
    return n + (n == "1" ? " second" : " seconds");
}

std::string count(int n, const std::string& one, const std::string& many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

// The track whose clips are the cut's shots (as proposal::momentsOf reads them): the first video track with clips of
// media, else the first such audio track.
const Track* mainTrack(const Project& p, const Sequence& s) {
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips) {
                const MediaItem* mi = c.enabled && !c.isGenerator() ? p.findMedia(c.mediaId) : nullptr;
                if (mi && mi->kind != MediaKind::Sequence) return &t;
            }
    return nullptr;
}

// Media seconds a clip shows at clip-local frame `local`.
double sourceSecondsAt(const Sequence& s, const Clip& c, double local) { return (c.sourceIn + c.sourceOffset(local)) / s.fpsValue(); }

// A picture clip of media (a video or a still) on a video track.
const MediaItem* pictureMedia(const Project& p, const Clip& c) {
    if (c.isGenerator() || !c.enabled) return nullptr;
    const MediaItem* mi = p.findMedia(c.mediaId);
    if (!mi || mi->kind == MediaKind::Sequence || (!mi->hasVideo && mi->kind != MediaKind::Image)) return nullptr;
    return mi;
}

bool hasEffect(const Clip& c, const std::string& type) {
    return std::any_of(c.effects.begin(), c.effects.end(), [&](const Effect& e) { return e.type == type; });
}

// ---- What is kept for the session -------------------------------------------------------------------------------
// The generator runs these recipes again for each new idea it looks for. A shot's shake or brightness is read from its
// footage once, and kept by its file (path, size and time written) and the part of it the clip shows; and a whole
// idea's outcome is kept by the cut it was made from. Both are bounded (the oldest let go), and shared between threads.

template <class T>
class Kept {
public:
    explicit Kept(size_t most) : most_(most) {}
    std::optional<T> find(const std::string& key) {
        std::lock_guard lock(mutex_);
        const auto it = map_.find(key);
        if (it == map_.end()) return std::nullopt;
        return it->second;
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

struct Measure {
    double value = -1;
    std::string motion;
};

Kept<Measure>& keptMeasures() {
    static auto* kept = new Kept<Measure>(1024);  // (kept for the session)
    return *kept;
}

std::atomic<int> footageReadCount{0};

// A file as it is now: its path, size and the time it was last written (a file replaced is measured again).
std::string fileStamp(const std::string& path) {
    const QFileInfo fi(QString::fromStdString(path));
    return path + '\n' + std::to_string(static_cast<long long>(fi.size())) + '\n' +
           std::to_string(static_cast<long long>(fi.lastModified().toMSecsSinceEpoch()));
}

std::string millis(double seconds) { return std::to_string(static_cast<long long>(std::llround(seconds * 1000))); }

// Removes the ranges from every track but those that hold only music, closing the gaps, then fits the music.
std::string rippleKeepingMusic(Project& p, Sequence& s, const std::vector<FrameRange>& ranges) {
    const FrameTime oldEnd = cutEnd(p, s);
    std::vector<size_t> held;
    for (size_t i = 0; i < s.audioTracks.size(); ++i) {
        Track& t = s.audioTracks[i];
        if (t.locked || t.clips.empty()) continue;
        if (std::all_of(t.clips.begin(), t.clips.end(), [&](const Clip& c) { return isMusic(p, s, c); })) {
            t.locked = true;
            held.push_back(i);
        }
    }
    const edit::Result r = rippleDeleteRanges(p, s, ranges);
    for (size_t i : held) s.audioTracks[i].locked = false;
    if (!r.ok) return r.error;
    fitMusicToCut(p, s, oldEnd);
    return {};
}

}  // namespace

bool isMusic(const Project& p, const Sequence& s, const Clip& c) {
    if (c.isGenerator()) return false;
    const auto loc = edit::locate(s, c.id);
    if (!loc || loc->track.kind != TrackKind::Audio) return false;
    for (Id id : edit::linkedClips(s, c.id))
        if (const auto other = edit::locate(s, id); other && other->track.kind == TrackKind::Video) return false;
    if (c.role == "Music") return true;
    if (!c.role.empty()) return false;
    const MediaItem* mi = p.findMedia(c.mediaId);
    return mi && mi->kind != MediaKind::Sequence && !mi->hasVideo && mi->hasAudio && (!mi->transcript || mi->transcript->empty());
}

FrameTime cutEnd(const Project& p, const Sequence& s) {
    FrameTime end = 0;
    bool any = false;
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips)
                if (!isMusic(p, s, c)) end = std::max(end, c.end()), any = true;
    return any ? end : s.duration();
}

void fitMusicToCut(Project& p, Sequence& s, FrameTime oldEnd) {
    const FrameTime end = cutEnd(p, s);
    const double fps = s.fpsValue();
    std::vector<Id> music;
    for (const Track& t : s.audioTracks)
        for (const Clip& c : t.clips)
            if (isMusic(p, s, c) && c.end() >= oldEnd - 1 && c.start < end && c.end() > end) music.push_back(c.id);
    for (Id id : music) {
        const Clip* c = edit::clipById(std::as_const(s), id);
        if (!c) continue;
        const FrameTime target = end - c->start;
        MusicFit fit;
        Id last = id;
        bool fitted = false;
        if (c->speed == 1.0 && !c->reverse && analyzeMusicFit(p, s, *c, target, fit) && fit.ok()) {
            const edit::Result r = applyMusicFit(p, s, id, fit);
            if (r.ok && !r.created.empty()) {
                last = r.created.back();
                fitted = true;
            }
        }
        Clip* tail = edit::clipById(s, last);
        if (!tail) continue;
        if (tail->end() > end) tail->duration = std::max<FrameTime>(1, end - tail->start);
        if (!fitted) edit::addTransition(p, s, last, edit::Edge::Out, "crossfade", std::max<FrameTime>(2, FrameTime(std::lround(fps))));
    }
}

Step trimPauses(Project& p, Sequence& s, double minPause, double keep) {
    const std::vector<TranscriptWord> words = sequenceTranscriptWords(p, s);
    if (words.empty()) return cannot("Nothing in the cut has been transcribed yet");
    const double fps = s.fpsValue();
    FillerOptions fo;
    fo.language = sequenceTranscriptLanguage(p, s);
    fo.custom = p.fillerWords;
    const std::vector<FrameRange> fillers = fillerWordRanges(words, fps, fo);
    const std::vector<FrameRange> pauses = pauseRanges(words, fps, minPause, keep);
    std::vector<FrameRange> all = fillers;
    all.insert(all.end(), pauses.begin(), pauses.end());
    all = mergeRanges(all);
    if (all.empty()) return cannot("There are no long pauses or filler words to take out");
    const std::vector<bool> mask = fillerWordMask(words, fo);
    const int fillerCount = int(std::count(mask.begin(), mask.end(), true));
    FrameTime removed = 0;
    for (const FrameRange& r : all) removed += r.second - r.first;
    if (const std::string why = rippleKeepingMusic(p, s, all); !why.empty()) return cannot(why);
    Step st;
    st.changed = int(all.size());
    std::string what;
    if (!pauses.empty()) what = count(int(pauses.size()), "pause", "pauses");
    if (fillerCount) what += (what.empty() ? "" : " and ") + count(fillerCount, "filler word", "filler words");
    st.why = "Takes out " + what + " (" + secondsText(double(removed) / fps) + ")";
    return st;
}

Step levelSound(Project& p, Sequence& s, const std::atomic<bool>* cancel) {
    MixOptions o;
    o.duck = false;
    std::string error;
    const std::vector<ClipMix> plan = planMix(p, s, o, {}, cancel, &error);
    if (plan.empty()) return cannot(error.empty() ? "There is no sound in the cut to level" : error);
    const int n = applyMix(p, s, plan, o);
    if (n == 0) return cannot("The sound is already level");
    Step st;
    st.changed = n;
    st.why = "Evens out the sound of " + count(n, "clip", "clips");
    return st;
}

Step lowerMusic(Project& p, Sequence& s, const std::atomic<bool>* cancel) {
    std::vector<int> speechTracks;
    std::vector<Id> speechIds;
    std::vector<Id> music;
    for (size_t i = 0; i < s.audioTracks.size(); ++i) {
        const Track& t = s.audioTracks[i];
        bool speech = false;
        for (const Clip& c : t.clips) {
            if (isMusic(p, s, c)) music.push_back(c.id);
            else speech = true;
        }
        if (speech && !t.muted) speechTracks.push_back(int(i)), speechIds.push_back(t.id);
    }
    if (music.empty()) return cannot("There is no music in the cut");
    if (speechTracks.empty()) return cannot("Nobody speaks in the cut");
    DuckOptions o;
    o.skipRoles = {"Music"};
    std::string error;
    const Spans spans = dialogueSpans(p, s, speechTracks, o, &error, cancel);
    if (spans.empty()) return cannot(error.empty() ? "No speech was heard in the cut" : error);
    int n = 0;
    for (Id id : music)
        if (Clip* c = edit::clipById(s, id); c && duckClipKept(*c, s, spans, o, speechIds)) ++n;
    if (n == 0) return cannot("The music is already lowered under speech");
    Step st;
    st.changed = n;
    st.why = "Lowers the music while people speak";
    return st;
}

double shotShake(const Project& p, const Sequence& s, const Clip& c, std::string* motion, const std::atomic<bool>* cancel) {
    const MediaItem* mi = pictureMedia(p, c);
    if (!mi || mi->kind == MediaKind::Image) return -1;
    // (what the stabiliser reads: the media seconds from the clip's first frame to its last)
    const std::string key = "shake\n" + fileStamp(mi->path) + '\n' + millis(sourceSecondsAt(s, c, 0)) + '\n' +
                            millis(sourceSecondsAt(s, c, double(c.duration - 1)));
    if (const std::optional<Measure> kept = keptMeasures().find(key)) {
        if (motion && kept->value >= 0) *motion = kept->motion;
        return kept->value;
    }
    ++footageReadCount;
    Measure out;
    std::string text, error;
    if (analyzeClipStabilization(p, s, c, text, {}, cancel, &error)) {
        CameraMotion m;
        if (cameraMotionFromString(text, m) && m.steps.size() >= 3) {
            const std::vector<Similarity> fix = stabilizationCorrections(m, 0.5, MotionModel::Translation);
            if (!fix.empty()) {
                double sum = 0;
                for (const Similarity& f : fix) sum += f.tx * f.tx + f.ty * f.ty;
                out.value = std::sqrt(sum / double(fix.size()));
                out.motion = text;
            }
        }
    }
    if (cancel && cancel->load()) return -1;  // (stopped part way: not measured)
    keptMeasures().keep(key, out);
    if (motion && out.value >= 0) *motion = out.motion;
    return out.value;
}

Step steadyShots(Project& p, Sequence& s, double shake, const std::atomic<bool>* cancel) {
    int n = 0, read = 0;
    for (Track& t : s.videoTracks) {
        if (t.locked) continue;
        for (Clip& c : t.clips) {
            if (hasEffect(c, "stabilize")) continue;
            std::string motion;
            const double wobble = shotShake(p, s, c, &motion, cancel);
            if (cancel && cancel->load()) return cannot("Cancelled");
            if (wobble < 0) continue;
            ++read;
            if (wobble <= shake) continue;
            Effect e = makeEffect(p, "stabilize");
            e.strings["motion"] = motion;
            c.effects.push_back(std::move(e));
            ++n;
        }
    }
    if (n == 0) return cannot(read ? "No shot in the cut is shaky" : "There is no video in the cut to steady");
    Step st;
    st.changed = n;
    st.why = "Steadies " + count(n, "shaky shot", "shaky shots");
    return st;
}

namespace {

// A picture clip's average brightness from `samplesWanted` frames across what it shows (one for a still); -1 when its
// footage cannot be read.
double brightnessOf(const MediaItem& mi, const Sequence& s, const Clip& c, int samplesWanted) {
    std::unique_ptr<reading::Pictures> pic = reading::openPictures(mi.path);
    if (!pic) return -1;
    const int samples = pic->still() ? 1 : samplesWanted;
    double sum = 0;
    long pixels = 0;
    for (int k = 0; k < samples; ++k) {
        const double t = pic->still() ? 0 : sourceSecondsAt(s, c, (k + 0.5) / samples * double(c.duration));
        const Frame16Ptr f = pic->frameAt(std::max(0.0, t), 64, 36);
        if (!f || f->half || f->px.size() < size_t(f->width) * size_t(f->height) * 4) continue;
        for (size_t i = 0; i + 3 < size_t(f->width) * size_t(f->height) * 4; i += 4) {
            sum += (0.2126 * f->px[i] + 0.7152 * f->px[i + 1] + 0.0722 * f->px[i + 2]) / 65535.0;
            ++pixels;
        }
    }
    return pixels ? sum / double(pixels) : -1;
}

}  // namespace

double shotBrightness(const Project& p, const Sequence& s, const Clip& c) {
    const MediaItem* mi = pictureMedia(p, c);
    if (!mi || mi->path.empty()) return -1;
    constexpr int kSamples = 5;
    std::string key = "brightness\n" + fileStamp(mi->path);
    for (int k = 0; k < kSamples; ++k) key += '\n' + millis(sourceSecondsAt(s, c, (k + 0.5) / kSamples * double(c.duration)));
    if (const std::optional<Measure> kept = keptMeasures().find(key)) return kept->value;
    ++footageReadCount;
    Measure out;
    out.value = brightnessOf(*mi, s, c, kSamples);
    keptMeasures().keep(key, out);
    return out.value;
}

int footageReads() { return footageReadCount.load(); }

Step brightenShots(Project& p, Sequence& s, double dark, const std::atomic<bool>* cancel) {
    int n = 0, read = 0;
    for (Track& t : s.videoTracks) {
        if (t.locked) continue;
        for (Clip& c : t.clips) {
            if (hasEffect(c, "color_correct")) continue;
            if (cancel && cancel->load()) return cannot("Cancelled");
            const double b = shotBrightness(p, s, c);
            if (b < 0) continue;
            ++read;
            if (b >= dark) continue;
            // Towards the middle grey of the picture: a stop for each halving below it, a quarter to two stops.
            Effect e = makeEffect(p, "color_correct");
            e.params["exposure"] = Param(std::clamp(std::log2(0.42 / std::max(b, 0.01)), 0.25, 2.0));
            c.effects.push_back(std::move(e));
            ++n;
        }
    }
    if (n == 0) return cannot(read ? "No shot in the cut is dark" : "There is no picture in the cut to brighten");
    Step st;
    st.changed = n;
    st.why = "Brightens " + count(n, "dark shot", "dark shots");
    return st;
}

Step addTitle(Project& p, Sequence& s, const std::string& text, double seconds) {
    if (text.empty()) return cannot("There is no text for the title");
    const FrameTime end = cutEnd(p, s);
    if (end <= 0) return cannot("There is no cut to put a title on");
    const FrameTime len = std::clamp<FrameTime>(FrameTime(std::lround(seconds * s.fpsValue())), 1, end);
    for (const Track& t : s.videoTracks)
        for (const Clip& c : t.clips)
            if (c.isGenerator() && !c.generator.s("text").empty() && c.start < len) return cannot("The cut already starts with a title");
    int track = -1;
    for (size_t i = 1; i < s.videoTracks.size() && track < 0; ++i) {
        const Track& t = s.videoTracks[i];
        if (!t.locked && std::none_of(t.clips.begin(), t.clips.end(), [&](const Clip& c) { return c.start < len && c.end() > 0; })) track = int(i);
    }
    if (track < 0) track = int(edit::addTrack(p, s, TrackKind::Video).index);
    Clip c = makeGeneratorClip(p, "title", len);
    c.generator.strings["text"] = text;
    c.start = 0;
    const edit::Result r = edit::overwrite(p, s, {TrackKind::Video, track}, c);
    if (!r.ok) return cannot(r.error);
    Step st;
    st.changed = 1;
    st.why = "Adds the title \"" + text + "\" at the start";
    return st;
}

Step addFades(Project& p, Sequence& s, double seconds) {
    const FrameTime end = cutEnd(p, s);
    FrameTime start = end;
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips)
                if (!isMusic(p, s, c)) start = std::min(start, c.start);
    if (end <= start) return cannot("There is no cut to fade");
    const FrameTime len = std::max<FrameTime>(2, FrameTime(std::lround(seconds * s.fpsValue())));
    // The clips at the very start and end, and the edge there, found first (adding a fade may add one to grouped clips).
    std::vector<std::pair<Id, edit::Edge>> edges;
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list) {
            if (t.locked) continue;
            for (const Clip& c : t.clips) {
                if (c.start == start) edges.push_back({c.id, edit::Edge::In});
                if (c.end() == end) edges.push_back({c.id, edit::Edge::Out});
            }
        }
    int n = 0;
    for (const auto& [id, edge] : edges) {
        const auto loc = edit::locate(s, id);
        if (!loc) continue;
        const Track& t = *trackAt(s, loc->track);
        const bool faded = std::any_of(t.transitions.begin(), t.transitions.end(),
                                       [&, id = id, edge = edge](const Transition& x) { return edge == edit::Edge::In ? x.clipB == id : x.clipA == id; });
        if (faded) continue;
        const bool sound = loc->track.kind == TrackKind::Audio;
        if (edit::addTransition(p, s, id, edge, sound ? "crossfade" : "cross_dissolve", len).ok) ++n;
    }
    if (n == 0) return cannot("The cut already fades in and out");
    Step st;
    st.changed = n;
    st.why = "Fades in at the start and out at the end";
    return st;
}

Step shortenTo(Project& p, Sequence& s, double seconds) {
    const double fps = s.fpsValue();
    if (!(seconds > 0)) return cannot("The length asked for is not positive");
    const FrameTime end = cutEnd(p, s);
    const FrameTime target = FrameTime(std::floor(seconds * fps + 1e-6));
    if (end <= target) return cannot("The cut is already " + secondsText(seconds) + " or shorter");
    const Track* main = mainTrack(p, s);
    if (!main) return cannot("There is no cut to shorten");
    std::vector<std::pair<FrameTime, FrameTime>> shots;
    for (const Clip& c : main->clips)
        if (c.enabled && !c.isGenerator() && p.findMedia(c.mediaId)) shots.push_back({c.start, c.end()});
    std::sort(shots.begin(), shots.end());
    FrameTime covered = 0;
    for (const auto& [a, b] : shots) covered += b - a;
    // Each shot keeps max(its floor, its length x k); the parts of the cut no shot covers stay as they are.
    const double budget = double(target - (end - covered));
    const double minimum = std::round(fps);
    double floors = 0;
    for (const auto& [a, b] : shots) floors += std::min(double(b - a), minimum);
    if (budget < floors) return cannot("The cut has too many shots to be " + secondsText(seconds) + " long");
    auto keptAt = [&](double k) {
        double sum = 0;
        for (const auto& [a, b] : shots) sum += std::floor(std::max(std::min(double(b - a), minimum), double(b - a) * k));
        return sum;
    };
    double lo = 0, hi = 1;
    for (int i = 0; i < 60; ++i) {
        const double mid = (lo + hi) / 2;
        (keptAt(mid) <= budget ? lo : hi) = mid;
    }
    // Cut each shot's end off, between words where it has some.
    const std::vector<TranscriptWord> words = sequenceTranscriptWords(p, s);
    std::vector<FrameRange> ranges;
    for (const auto& [a, b] : shots) {
        const FrameTime keep = FrameTime(std::floor(std::max(std::min(double(b - a), minimum), double(b - a) * lo)));
        FrameTime at = a + keep;
        for (const TranscriptWord& w : words) {
            const FrameTime ws = FrameTime(std::floor(w.start * fps)), we = FrameTime(std::ceil(w.end * fps));
            if (ws < at && at < we && ws > a) at = ws;  // (not in the middle of a word)
        }
        if (at < b) ranges.push_back({at, b});
    }
    if (ranges.empty()) return cannot("The cut is already " + secondsText(seconds) + " or shorter");
    if (const std::string why = rippleKeepingMusic(p, s, ranges); !why.empty()) return cannot(why);
    Step st;
    st.changed = int(ranges.size());
    st.why = "Shortens the cut from " + secondsText(double(end) / fps) + " to " + secondsText(double(cutEnd(p, s)) / fps);
    return st;
}

proposal::EditPlan polishedPlan(const Project& p, Id target, const Sequence& cut) {
    proposal::EditPlan plan;
    plan.sequence = target;
    plan.applyAs = proposal::ApplyAs::NewVersion;
    plan.moments = proposal::momentsOf(p, cut);
    const Sequence* was = p.findSequence(target);
    plan.polished = std::make_shared<proposal::PolishedCut>(proposal::PolishedCut{cut, was ? proposal::stateOf(*was) : std::string()});
    return plan;
}

// ---- The ideas ------------------------------------------------------------------------------------------------------

namespace {

using StepFn = Step (*)(Project&, Sequence&, const ideas::Settings&, const std::atomic<bool>* cancel);

// Media as a polish idea's outcome depends on it: the file as it is now, its length and what was transcribed of it.
void addMediaStamp(QCryptographicHash& h, const MediaItem& m) {
    h.addData(QByteArray::fromStdString(std::to_string(qulonglong(m.id)) + '\n' + fileStamp(m.path) + '\n' + millis(m.duration) + '\n' +
                                        std::to_string(int(m.kind)) + std::to_string(int(m.hasVideo)) + std::to_string(int(m.hasAudio)) + '\n'));
    if (m.transcript) {
        h.addData(QByteArray::fromStdString(m.transcript->language + '\n'));
        for (const TranscriptSegment& seg : m.transcript->segments)
            for (const TranscriptWord& w : seg.words) h.addData(QByteArray::fromStdString(w.text + '\t' + millis(w.start) + '\t' + millis(w.end) + '\n'));
    }
}

// What a polish idea's outcome is made from: the recipe and its settings, the cut (its clips, transitions and tracks,
// its rate and size), the media it plays, the project's own filler words and name (a title's text), and the active
// sequence's shutter (new effects take it).
std::string outcomeKey(const std::string& recipe, const Project& p, Id target, const Sequence& s, const ideas::Settings& settings) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(QByteArray::fromStdString("montage-polish-outcome 1\n" + recipe + '\n' + ideas::settingsKey(settings) + '\n' + std::to_string(qulonglong(target)) +
                                        '\n' + std::to_string(s.fps.num) + '/' + std::to_string(s.fps.den) + ' ' + std::to_string(s.width) + 'x' +
                                        std::to_string(s.height) + '\n' + p.name + '\n' + s.name + '\n'));
    for (const std::string& w : p.fillerWords) h.addData(QByteArray::fromStdString(w + '\n'));
    if (const Sequence* active = p.findSequence(p.activeSequence)) h.addData(QByteArray::fromStdString("shutter " + std::to_string(active->shutterAngle) + '\n'));
    h.addData(QByteArray::fromStdString(proposal::stateOf(s)));
    std::set<Id> media;
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips)
                if (c.mediaId) media.insert(c.mediaId);
    for (Id id : media)
        if (const MediaItem* m = p.findMedia(id)) addMediaStamp(h, *m);
    return h.result().toHex().toStdString();
}

Kept<ideas::Outcome>& keptOutcomes() {
    static auto* kept = new Kept<ideas::Outcome>(64);  // (kept for the session)
    return *kept;
}

class PolishRecipe final : public ideas::Recipe {
public:
    PolishRecipe(std::string id, std::string name, unsigned needs, StepFn step, bool lengths = false)
        : id_(std::move(id)), name_(std::move(name)), needs_(needs), step_(step), lengths_(lengths) {}
    std::string id() const override { return id_; }
    std::string name() const override { return name_; }
    ideas::Kind kind() const override { return ideas::Kind::Polish; }
    unsigned needs() const override { return needs_; }
    bool seeded() const override { return false; }  // (the cut changed as it says, whatever the seed)
    double suits(const ideas::Material& m) const override {
        const Sequence* s = m.p().findSequence(m.sequence ? m.sequence : m.p().activeSequence);
        if (!s || proposal::momentsOf(m.p(), *s).empty()) return 0;
        if ((needs_ & ideas::NeedTranscript) && sequenceTranscriptWords(m.p(), *s).empty()) return 0;
        return 1;
    }
    ideas::Choices choices(const ideas::Material& m) const override {
        ideas::Choices c;
        if (!lengths_) return c;
        const Sequence* s = m.p().findSequence(m.sequence ? m.sequence : m.p().activeSequence);
        const double now = s ? double(cutEnd(m.p(), *s)) / s->fpsValue() : 0;
        for (double len : {5.0, 10.0, 15.0, 30.0, 45.0, 60.0, 90.0, 120.0})
            if (len < now) c.seconds.push_back(len);
        return c;
    }
    ideas::Outcome make(const ideas::Material& m, const ideas::Settings& settings, uint64_t) const override {
        ideas::Outcome out;
        const Project& p = m.p();
        const Id target = m.sequence ? m.sequence : p.activeSequence;
        const Sequence* s = p.findSequence(target);
        if (!s || proposal::momentsOf(p, *s).empty()) {
            out.cannot = "There is no cut to polish yet";
            return out;
        }
        // The same cut, media and settings make the same outcome: kept from the last time (nothing read again).
        const std::string key = outcomeKey(id_, p, target, *s, settings);
        if (std::optional<ideas::Outcome> kept = keptOutcomes().find(key)) return std::move(*kept);
        Project work = p;
        Sequence& cut = *work.findSequence(target);
        const Step st = step_(work, cut, settings, m.cancel);
        if (m.cancelled()) {
            out.cannot = "Cancelled";  // (not kept: it was stopped part way)
            return out;
        }
        if (!st.cannot.empty()) {
            out.cannot = st.cannot;
        } else {
            out.plan = polishedPlan(p, target, cut);
            out.plan.title = lengths_ ? ideas::templateTitle(name_, settings.seconds) : name_;
            out.why = st.why;
        }
        keptOutcomes().keep(key, out);
        return out;
    }

private:
    std::string id_, name_;
    unsigned needs_;
    StepFn step_;
    bool lengths_;
};

// The title's text: the theme's words when the idea has some, else the project's name, else the cut's.
std::string titleText(const Project& p, const Sequence& s, const ideas::Settings& settings) {
    if (!settings.subject.empty()) return settings.subject;
    if (!p.name.empty() && p.name != "Untitled") return p.name;
    return s.name;
}

}  // namespace

const ideas::RecipeList& recipes() {
    using ideas::NeedCut, ideas::NeedTranscript;
    static const ideas::RecipeList list = [] {
        ideas::RecipeList l;
        auto add = [&](const char* id, const char* name, unsigned needs, StepFn fn, bool lengths = false) {
            l.push_back(std::make_shared<PolishRecipe>(id, name, needs, fn, lengths));
        };
        using Cancel = const std::atomic<bool>*;
        add("trim-pauses", "Trim pauses", NeedCut | NeedTranscript, [](Project& p, Sequence& s, const ideas::Settings&, Cancel) { return trimPauses(p, s); });
        add("level-sound", "Level the sound", NeedCut, [](Project& p, Sequence& s, const ideas::Settings&, Cancel c) { return levelSound(p, s, c); });
        add("lower-music", "Lower music under speech", NeedCut, [](Project& p, Sequence& s, const ideas::Settings&, Cancel c) { return lowerMusic(p, s, c); });
        add("steady-shots", "Steady shaky shots", NeedCut,
            [](Project& p, Sequence& s, const ideas::Settings&, Cancel c) { return steadyShots(p, s, kShakyShot, c); });
        add("brighten-shots", "Brighten dark shots", NeedCut,
            [](Project& p, Sequence& s, const ideas::Settings&, Cancel c) { return brightenShots(p, s, kDarkShot, c); });
        add("add-title", "Add a title", NeedCut,
            [](Project& p, Sequence& s, const ideas::Settings& o, Cancel) { return addTitle(p, s, titleText(p, s, o)); });
        add("fades", "Fade in and out", NeedCut, [](Project& p, Sequence& s, const ideas::Settings&, Cancel) { return addFades(p, s); });
        add("shorten", "Shorten", NeedCut, [](Project& p, Sequence& s, const ideas::Settings& o, Cancel) { return shortenTo(p, s, o.seconds); },
            true);
        return l;
    }();
    return list;
}

}  // namespace montage::polish
