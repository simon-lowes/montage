#include "CaptionTools.h"

#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <unordered_map>

#include "EditOps.h"
#include "StoredAnalysis.h"

namespace montage {

namespace {

double rate(Rational fps) { return fps.valid() ? fps.toDouble() : 30.0; }

// Characters on screen: line breaks do not count.
int characters(const std::string& text) {
    QString t = QString::fromStdString(text);
    t.remove('\n');
    return int(t.toUcs4().size());
}

std::vector<bool> chosen(size_t n, const std::vector<size_t>& indices) {
    std::vector<bool> on(n, indices.empty());
    for (size_t i : indices)
        if (i < n) on[i] = true;
    return on;
}

std::string number(double v, int decimals) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

// Frames a caption needs on screen to be read: the shortest a caption may be, or its characters at the most a second.
FrameTime framesToRead(const Caption& c, double f, const CaptionLimits& limits) {
    return std::max<FrameTime>(FrameTime(std::ceil(limits.minSeconds * f - 1e-9)),
                               FrameTime(std::ceil(characters(c.text) / std::max(1.0, limits.maxCps) * f - 1e-9)));
}

// When the caption's speech ends, from its word times (the last word's start and its letters at the reading speed); -1
// when its word times are not known.
double speechEnd(const Caption& c, double f, const CaptionLimits& limits) {
    const QStringList words = QString::fromStdString(c.text).simplified().split(' ', Qt::SkipEmptyParts);
    if (words.isEmpty() || c.wordTimes.size() != size_t(words.size())) return -1;
    const double last = double(c.start) + c.wordTimes.back() * double(c.end - c.start);
    return last + double(words.back().toUcs4().size()) / std::max(1.0, limits.maxCps) * f;
}

// The shot change at or before `t` and the one after it (-1 and max when there is none).
std::pair<FrameTime, FrameTime> shotChangesAround(const std::vector<FrameTime>& cuts, FrameTime t) {
    const auto it = std::upper_bound(cuts.begin(), cuts.end(), t);
    return {it == cuts.begin() ? FrameTime(-1) : *(it - 1), it == cuts.end() ? std::numeric_limits<FrameTime>::max() : *it};
}

}  // namespace

int shotChangeZone(Rational fps, const CaptionLimits& limits) {
    if (!(limits.shotZoneSeconds > 0)) return 0;
    return std::max(1, int(std::floor(std::min(limits.shotZoneSeconds, 10.0) * rate(fps) + 0.5 - 1e-6)));
}

std::vector<FrameTime> captionShotChanges(const Sequence& seq, const Project* project) {
    const FrameTime last = seq.duration();
    std::set<FrameTime> out;
    std::vector<Id> through = edit::throughEdits(seq);
    std::sort(through.begin(), through.end());
    std::unordered_map<Id, const Clip*> byId;  // (the first with it, as edit::clipById finds)
    if (std::any_of(seq.videoTracks.begin(), seq.videoTracks.end(), [](const Track& t) { return !t.muted && !t.transitions.empty(); }))
        for (const std::vector<Track>* tracks : {&seq.videoTracks, &seq.audioTracks})
            for (const Track& t : *tracks)
                for (const Clip& c : t.clips) byId.emplace(c.id, &c);
    auto clipOf = [&byId](Id id) {
        const auto it = id ? byId.find(id) : byId.end();
        return it == byId.end() ? nullptr : it->second;
    };
    auto picture = [](const Clip& c) { return c.enabled && !c.isGenerator(); };
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        const Track& t = seq.videoTracks[ti];
        if (t.muted) continue;
        // (edits the picture runs straight through or dissolves across)
        std::set<FrameTime> smooth;
        for (const Clip& c : t.clips)
            if (std::binary_search(through.begin(), through.end(), c.id)) smooth.insert(c.end());
        for (const Transition& tr : t.transitions) {
            if (const Clip* b = clipOf(tr.clipB)) smooth.insert(b->start);
            else if (const Clip* a = clipOf(tr.clipA)) smooth.insert(a->end());
        }
        auto hidden = [&](FrameTime f) {
            for (size_t up = ti + 1; up < seq.videoTracks.size(); ++up) {
                if (seq.videoTracks[up].muted) continue;
                // (a track's clips are in order and never overlap: only the first ending after `f` can cover it)
                const std::vector<Clip>& above = seq.videoTracks[up].clips;
                const auto c = std::partition_point(above.begin(), above.end(), [f](const Clip& x) { return x.end() <= f; });
                if (c != above.end() && picture(*c) && c->start <= f - 1) return true;
            }
            return false;
        };
        for (const Clip& c : t.clips) {
            if (!picture(c)) continue;
            for (const FrameTime f : {c.start, c.end()})
                if (f > 0 && f < last && !smooth.count(f) && !hidden(f)) out.insert(f);
            // (those found inside it: on its source, where the clip shows them now)
            for (const Marker& m : c.markers)
                if (m.shotChange)
                    // (the frame showing the source frame after the cut; played backwards, the cut follows it)
                    if (FrameTime f = c.markerFrame(m); f >= 0 && (f += c.reverse ? 1 : 0) > 0 && f < last && !hidden(f)) out.insert(f);
            // (and those its footage was analysed for, in seconds of the file: on its source too)
            const MediaItem* item = project ? project->findMedia(c.mediaId) : nullptr;
            if (item && item->analysis && item->analysis->has(AnalysisKind::SceneCuts))
                for (const double seconds : item->analysis->cuts) {
                    Marker m;
                    m.t = FrameTime(std::llround(seconds * rate(seq.fps)));
                    if (FrameTime f = c.markerFrame(m); f >= 0 && (f += c.reverse ? 1 : 0) > 0 && f < last && !hidden(f)) out.insert(f);
                }
        }
    }
    for (const Marker& m : seq.markers)
        if (m.shotChange && m.t > 0) out.insert(m.t);  // (wherever it is: captions may run on past the picture)
    return {out.begin(), out.end()};
}

std::vector<Id> footageWantingShotChanges(const Project& project, const Sequence& seq) {
    std::vector<Id> out;
    for (const Track& t : seq.videoTracks) {
        if (t.muted) continue;
        for (const Clip& c : t.clips) {
            if (!c.enabled || c.isGenerator() || std::find(out.begin(), out.end(), c.mediaId) != out.end()) continue;
            const MediaItem* m = project.findMedia(c.mediaId);
            if (!m || m->kind != MediaKind::Video || m->path.empty() || (m->analysis && m->analysis->tried(AnalysisKind::SceneCuts))) continue;
            out.push_back(c.mediaId);
        }
    }
    return out;
}

bool storeShotChanges(Project& project, Id media, const std::string& path, const std::vector<double>& cuts, const std::string& error) {
    MediaItem* m = project.findMedia(media);
    if (!m || m->path != path) return false;
    StoredAnalysis a = m->analysis ? *m->analysis : StoredAnalysis{};
    if (a.tried(AnalysisKind::SceneCuts)) return false;
    if (error.empty()) {
        a.cuts = cuts;
        std::sort(a.cuts.begin(), a.cuts.end());
        a.markDone(AnalysisKind::SceneCuts);
    } else {
        a.markFailed(AnalysisKind::SceneCuts, error);
    }
    m->analysis = std::make_shared<const StoredAnalysis>(std::move(a));
    return true;
}

int markShotChangeOnLinked(Sequence& seq, Id clipId, FrameTime frame) {
    int made = 0;
    for (const Id id : edit::linkedClips(seq, clipId)) {
        Clip* l = id == clipId ? nullptr : edit::clipById(seq, id);
        if (!l || l->isGenerator() || frame < l->start || frame >= l->end()) continue;
        if (std::any_of(l->markers.begin(), l->markers.end(), [&](const Marker& k) { return k.shotChange && l->markerFrame(k) == frame; })) continue;
        Marker m;
        m.name = "Shot change";
        m.shotChange = true;
        // (its own source time for that frame: sound synchronised from another file starts elsewhere)
        const double source = l->sourceFrameAt(frame);
        for (const FrameTime at : {FrameTime(std::llround(source)), FrameTime(std::floor(source)), FrameTime(std::ceil(source))}) {
            m.t = at;
            if (l->markerFrame(m) != frame) continue;
            l->markers.push_back(m);
            std::stable_sort(l->markers.begin(), l->markers.end(), [](const Marker& x, const Marker& y) { return x.t < y.t; });
            ++made;
            break;
        }
    }
    return made;
}

bool markShotChange(Sequence& seq, FrameTime f) {
    const std::vector<FrameTime> have = captionShotChanges(seq);
    if (std::binary_search(have.begin(), have.end(), f)) return false;
    auto byTime = [](const Marker& x, const Marker& y) { return x.t < y.t; };
    Marker m;
    m.name = "Shot change";
    m.shotChange = true;
    // The picture shown at `f`: the top track's clip there. A cut is marked inside a clip, not on its edges.
    for (size_t ti = seq.videoTracks.size(); ti-- > 0;) {
        Track& t = seq.videoTracks[ti];
        if (t.muted) continue;
        const auto shown = std::find_if(t.clips.begin(), t.clips.end(), [f](const Clip& c) {
            return c.enabled && !c.isGenerator() && c.start <= f - 1 && f < c.end();
        });
        if (shown == t.clips.end()) continue;
        Clip& c = *shown;
        // (played backwards, the cut follows the marked frame: captionShotChanges)
        const FrameTime frame = f - (c.reverse ? 1 : 0);
        const double source = c.sourceFrameAt(frame);
        for (const FrameTime at : {FrameTime(std::llround(source)), FrameTime(std::floor(source)), FrameTime(std::ceil(source))}) {
            m.t = at;
            if (c.markerFrame(m) != frame) continue;
            c.markers.push_back(m);
            std::stable_sort(c.markers.begin(), c.markers.end(), byTime);
            markShotChangeOnLinked(seq, c.id, frame);
            return true;
        }
        break;  // (the picture on top is the one a viewer sees cut: none below it is marked instead)
    }
    m.t = f;
    seq.markers.push_back(m);
    std::stable_sort(seq.markers.begin(), seq.markers.end(), byTime);
    return true;
}

double captionCps(const Caption& c, Rational fps) {
    const double seconds = double(c.end - c.start) / rate(fps);
    return seconds > 0 ? characters(c.text) / seconds : 0.0;
}

std::vector<unsigned> checkCaptions(const std::vector<Caption>& captions, Rational fps, const CaptionLimits& limits,
                                    const std::vector<FrameTime>& shotChanges) {
    const double f = rate(fps);
    const FrameTime zone = shotChanges.empty() ? 0 : shotChangeZone(fps, limits), gap = std::max(0, limits.minGapFrames);
    std::vector<unsigned> out(captions.size(), 0);
    for (size_t i = 0; i < captions.size(); ++i) {
        const Caption& c = captions[i];
        unsigned issues = 0;
        if (captionCps(c, fps) > limits.maxCps + 1e-9) issues |= kCaptionTooFast;
        const QStringList lines = QString::fromStdString(c.text).split('\n');
        if (std::any_of(lines.begin(), lines.end(), [&](const QString& l) { return int(l.toUcs4().size()) > limits.maxLineChars; }))
            issues |= kCaptionLineTooLong;
        if (int(lines.size()) > limits.maxLines) issues |= kCaptionTooManyLines;
        const double seconds = double(c.end - c.start) / f;
        if (seconds + 1e-9 < limits.minSeconds) issues |= kCaptionTooShort;
        if (seconds - 1e-9 > limits.maxSeconds) issues |= kCaptionTooLong;
        if (i + 1 < captions.size() && captions[i + 1].start - c.end < limits.minGapFrames) issues |= kCaptionGapTooSmall;
        if (zone > 0) {
            // Starting on a shot change, or half a second (the zone) from one; ending the gap before one, or the zone
            // from one; across one only where the speech goes on.
            const auto [before, after] = shotChangesAround(shotChanges, c.start);
            if ((before >= 0 && c.start != before && c.start - before < zone) || after - c.start < zone) issues |= kCaptionNearShotChange;
            // (once it ends the gap before one, a second just after that, a flash frame, is behind it)
            bool cleared = false;
            for (auto it = std::lower_bound(shotChanges.begin(), shotChanges.end(), c.end - zone + 1);
                 it != shotChanges.end() && *it < c.end + zone; ++it) {
                if (c.end == *it - gap) cleared = true;
                else if (*it > c.start && !cleared) issues |= kCaptionNearShotChange;
            }
            const double spoken = speechEnd(c, f, limits);
            for (auto it = std::lower_bound(shotChanges.begin(), shotChanges.end(), c.start + zone); it != shotChanges.end() && *it + zone <= c.end; ++it)
                if (spoken < 0 || spoken <= double(*it)) issues |= kCaptionCrossesShotChange;
        }
        out[i] = issues;
    }
    return out;
}

namespace {
const char* const kTooFast = "%1 characters a second (%2 at most)";
const char* const kLineTooLong = "a line of %1 characters (%2 at most)";
const char* const kTooManyLines = "%1 lines (%2 at most)";
const char* const kTooShort = "on screen %1 s (%2 s at least)";
const char* const kTooLong = "on screen %1 s (%2 s at most)";
const char* const kGapTooSmall = "the next one follows too closely (%1 frames apart at least)";
const char* const kNearShotChange = "starts or ends within %1 frames of a shot change (start on it, or end %2 frames before it)";
const char* const kCrossesShotChange = "stays up across a shot change (keep it there only if the speech does)";
}  // namespace

std::vector<std::string> captionIssueTexts() {
    return {kTooFast, kLineTooLong, kTooManyLines, kTooShort, kTooLong, kGapTooSmall, kNearShotChange, kCrossesShotChange};
}

std::string describeCaptionIssues(unsigned issues, const Caption& c, Rational fps, const CaptionLimits& limits,
                                  const std::function<std::string(const std::string&)>& translate) {
    std::vector<std::string> parts;
    auto say = [&](const char* text, const std::string& a = {}, const std::string& b = {}) {
        std::string s = translate ? translate(text) : text;
        for (const auto& [mark, value] : {std::pair{"%1", a}, {"%2", b}})
            if (const size_t at = s.find(mark); at != std::string::npos) s.replace(at, 2, value);
        parts.push_back(s);
    };
    const double seconds = double(c.end - c.start) / rate(fps);
    if (issues & kCaptionTooFast)
        say(kTooFast, number(captionCps(c, fps), 1), number(limits.maxCps, 0));
    if (issues & kCaptionLineTooLong) {
        int longest = 0;
        for (const QString& l : QString::fromStdString(c.text).split('\n')) longest = std::max(longest, int(l.toUcs4().size()));
        say(kLineTooLong, std::to_string(longest), std::to_string(limits.maxLineChars));
    }
    if (issues & kCaptionTooManyLines)
        say(kTooManyLines, std::to_string(QString::fromStdString(c.text).split('\n').size()), std::to_string(limits.maxLines));
    if (issues & kCaptionTooShort) say(kTooShort, number(seconds, 2), number(limits.minSeconds, 2));
    if (issues & kCaptionTooLong) say(kTooLong, number(seconds, 1), number(limits.maxSeconds, 0));
    if (issues & kCaptionGapTooSmall) say(kGapTooSmall, std::to_string(limits.minGapFrames));
    if (issues & kCaptionNearShotChange) say(kNearShotChange, std::to_string(shotChangeZone(fps, limits)), std::to_string(limits.minGapFrames));
    if (issues & kCaptionCrossesShotChange) say(kCrossesShotChange);
    std::string out;
    for (const std::string& p : parts) out += (out.empty() ? "" : "\n") + p;
    return out;
}

int fixCaptionTiming(std::vector<Caption>& captions, Rational fps, const CaptionLimits& limits, const std::vector<FrameTime>& shotChanges) {
    const double f = rate(fps);
    const FrameTime gap = std::max(0, limits.minGapFrames);
    const FrameTime chain = FrameTime(std::llround(limits.chainSeconds * f));
    const FrameTime longest = FrameTime(std::llround(limits.maxSeconds * f));
    const FrameTime zone = shotChanges.empty() ? 0 : shotChangeZone(fps, limits);
    const std::vector<Caption> before = captions;
    // Starts within the zone after a shot change go back to it (the caption before ending the gap before it).
    if (zone > 0)
        for (size_t i = 0; i < captions.size(); ++i) {
            Caption& c = captions[i];
            const FrameTime cut = shotChangesAround(shotChanges, c.start).first;
            if (cut < 0 || c.start == cut || c.start - cut >= zone || c.end - cut > longest) continue;
            if (i > 0 && captions[i - 1].end > cut - gap) {
                Caption& prev = captions[i - 1];
                // (not when the one before would be left too short to read)
                if (cut - gap - prev.start < std::min(framesToRead(prev, f, limits), prev.end - prev.start)) continue;
                prev.end = cut - gap;
            }
            const double length = double(c.end - c.start);
            for (double& w : c.wordTimes) w = (double(c.start - cut) + w * length) / double(c.end - cut);  // (the words stay where they are said)
            c.start = cut;
        }
    for (size_t i = 0; i < captions.size(); ++i) {
        Caption& c = captions[i];
        const bool hasNext = i + 1 < captions.size();
        const FrameTime limit = hasNext ? captions[i + 1].start - gap : std::numeric_limits<FrameTime>::max();
        // As long as it needs to be read, within the longest a caption may stay.
        const FrameTime needed = framesToRead(c, f, limits);
        FrameTime end = c.end;
        if (end - c.start < needed) end = std::max(end, std::min(c.start + needed, c.start + longest));
        end = std::min(end, limit);
        // A short pause before the next caption closes up to the minimum gap (a chained pair reads better).
        if (hasNext && limit - end > 0 && limit + gap - end < chain) end = limit;
        // (not lengthened up to or over a shot change: to the gap before it at most; one it ends on counts)
        if (zone > 0 && end > c.end)
            if (const FrameTime cut = shotChangesAround(shotChanges, c.end - 1).second; end > cut - gap) end = std::max(c.end, cut - gap);
        end = std::max(end, c.start + 1);
        c.end = end;
    }
    // Ends: to the gap before the shot change they are near, or the speech has finished by.
    if (zone > 0)
        for (size_t i = 0; i < captions.size(); ++i) {
            Caption& c = captions[i];
            const FrameTime limit = i + 1 < captions.size() ? captions[i + 1].start - gap : std::numeric_limits<FrameTime>::max();
            const double spoken = speechEnd(c, f, limits);
            FrameTime to = -1;
            for (auto it = std::lower_bound(shotChanges.begin(), shotChanges.end(), c.start + 1); it != shotChanges.end() && *it < c.end + zone; ++it) {
                const FrameTime cut = *it, at = cut - gap;
                if (c.end == at) break;
                if (c.end < at) {
                    // (ending within the zone before it: on to the gap before it)
                    if (cut - c.end < zone && at <= limit && at - c.start <= longest) to = at;
                    break;
                }
                // Ending on it, within the zone after it, or long after it with the speech over by it: back to the gap before it.
                const bool near = c.end < cut + zone, spokenBy = spoken >= 0 && spoken <= double(cut) && c.start + zone <= cut;
                if ((near || spokenBy) && at - c.start >= framesToRead(c, f, limits) && at > c.start) {
                    to = at;
                    break;
                }
            }
            if (to >= 0 && to != c.end) {
                const double length = double(to - c.start);
                for (double& w : c.wordTimes) w = std::min(1.0, w * double(c.end - c.start) / length);
                c.end = to;
            }
        }
    int changed = 0;
    for (size_t i = 0; i < captions.size(); ++i) changed += captions[i].start != before[i].start || captions[i].end != before[i].end;
    return changed;
}

bool shiftCaptions(std::vector<Caption>& captions, const std::vector<size_t>& indices, FrameTime delta) {
    const std::vector<bool> on = chosen(captions.size(), indices);
    // Not before the start: the earliest chosen caption stops at frame 0.
    for (size_t i = 0; i < captions.size(); ++i)
        if (on[i]) delta = std::max(delta, -captions[i].start);
    if (delta == 0) return false;
    bool any = false;
    for (size_t i = 0; i < captions.size(); ++i)
        if (on[i]) {
            captions[i].start += delta;
            captions[i].end += delta;
            any = true;
        }
    if (any) normalizeCaptions(captions);
    return any;
}

bool syncCaptions(std::vector<Caption>& captions, FrameTime fromA, FrameTime toA, FrameTime fromB, FrameTime toB) {
    if (fromA == fromB) return false;
    const double scale = double(toB - toA) / double(fromB - fromA);
    auto map = [&](FrameTime t) { return std::max<FrameTime>(0, FrameTime(std::llround(double(toA) + double(t - fromA) * scale))); };
    for (Caption& c : captions) {
        const FrameTime a = map(c.start), b = map(c.end);
        c.start = a;
        c.end = std::max(b, a + 1);
    }
    normalizeCaptions(captions);
    return true;
}

int replaceInCaptions(std::vector<Caption>& captions, const std::vector<size_t>& indices, const std::string& find,
                      const std::string& replace, bool caseSensitive, bool wholeWords) {
    if (find.empty()) return 0;
    QString pattern = QRegularExpression::escape(QString::fromStdString(find));
    if (wholeWords) pattern = QStringLiteral("\\b") + pattern + QStringLiteral("\\b");
    QRegularExpression re(pattern, QRegularExpression::UseUnicodePropertiesOption |
                                       (caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption));
    const QString with = QString::fromStdString(replace);
    const std::vector<bool> on = chosen(captions.size(), indices);
    int count = 0;
    for (size_t i = 0; i < captions.size(); ++i) {
        if (!on[i]) continue;
        QString text = QString::fromStdString(captions[i].text);
        int n = 0;
        for (auto it = re.globalMatch(text); it.hasNext(); it.next()) ++n;
        if (!n) continue;
        // Literal replacement: no backreferences in what the user typed.
        QString out;
        qsizetype from = 0;
        for (auto it = re.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            out += text.mid(from, m.capturedStart() - from) + with;
            from = m.capturedEnd();
        }
        out += text.mid(from);
        captions[i].text = out.toStdString();
        captions[i].wordTimes.clear();  // the words changed
        count += n;
    }
    if (count) normalizeCaptions(captions);
    return count;
}

bool placeCaptions(std::vector<Caption>& captions, const std::vector<size_t>& indices, int vertical, int align) {
    const std::vector<bool> on = chosen(captions.size(), indices);
    bool any = false;
    for (size_t i = 0; i < captions.size(); ++i)
        if (on[i]) {
            Caption& c = captions[i];
            const int v = vertical < 0 ? c.vertical : vertical, a = align < 0 ? c.align : align;
            if (c.vertical == v && c.align == a) continue;
            c.vertical = v;
            c.align = a;
            any = true;
        }
    return any;
}

int raiseCaptionsOverTitles(std::vector<Caption>& captions, const Sequence& seq) {
    // Where low titles are on screen.
    std::vector<std::pair<FrameTime, FrameTime>> spans;
    for (const Track& track : seq.videoTracks) {
        if (track.muted) continue;
        for (const Clip& c : track.clips) {
            if (!c.enabled || (c.generator.type != "title" && c.generator.type != "title3d")) continue;
            // Lower Left, Centre or Right, or placed (with the clip's own position) below the middle fifth.
            const int anchor = int(std::lround(c.generator.p("anchor", 0)));
            const double y = c.generator.p("pos_y", 0) + c.motion.p("pos_y", 0);
            const bool low = (anchor >= 1 && anchor <= 3) || (anchor == 0 && y > 0.1 * seq.height);
            if (low && int(std::lround(c.generator.p("motion", 0))) != 1) spans.emplace_back(c.start, c.end());
        }
    }
    int moved = 0;
    for (Caption& cap : captions) {
        if (cap.vertical == kCaptionTop) continue;
        const bool covered = std::any_of(spans.begin(), spans.end(), [&](const auto& s) { return s.first < cap.end && cap.start < s.second; });
        if (covered) {
            cap.vertical = kCaptionTop;
            ++moved;
        }
    }
    return moved;
}

}  // namespace montage
