#include "VersionCompare.h"

#include <algorithm>
#include <map>
#include <set>

#include "History.h"
#include "Interpretation.h"

namespace montage {

const char* versionAreaName(VersionDifference::Area a) {
    switch (a) {
        case VersionDifference::SequenceArea: return "Sequence";
        case VersionDifference::ClipArea: return "Clip";
        case VersionDifference::MarkerArea: return "Marker";
        case VersionDifference::MediaArea: return "Media";
        case VersionDifference::OtherArea: return "Other";
    }
    return "";
}

namespace {

std::string trackName(TrackRef t) { return (t.kind == TrackKind::Video ? "V" : "A") + std::to_string(t.index + 1); }

std::string rateText(Rational r) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.3f", r.toDouble());
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s + " fps";
}

// The project as versions are compared: the playheads and marks set aside (playback moves them).
Project withoutMarks(Project p) {
    for (Sequence& s : p.sequences) s.playhead = 0, s.inPoint = s.outPoint = -1;
    return p;
}

std::string fileName(const std::string& read) {
    const std::string path = uninterpretedPath(read);
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void sequenceChanges(const Sequence& a, const Sequence& b, std::vector<VersionDifference>& out) {
    auto add = [&](const std::string& details) {
        VersionDifference d;
        d.area = VersionDifference::SequenceArea;
        d.change = "Changed";
        d.sequence = b.id;
        d.sequenceName = b.name;
        d.name = b.name;
        d.fps = b.fps;
        d.details = details;
        out.push_back(d);
    };
    if (a.name != b.name) add("renamed: " + a.name + " → " + b.name);
    if (a.width != b.width || a.height != b.height)
        add(std::to_string(a.width) + "×" + std::to_string(a.height) + " → " + std::to_string(b.width) + "×" + std::to_string(b.height));
    if (!(a.fps == b.fps)) add(rateText(a.fps) + " → " + rateText(b.fps));
    if (a.videoTracks.size() != b.videoTracks.size() || a.audioTracks.size() != b.audioTracks.size())
        add("tracks: " + std::to_string(a.videoTracks.size()) + " video, " + std::to_string(a.audioTracks.size()) + " audio → " +
            std::to_string(b.videoTracks.size()) + " video, " + std::to_string(b.audioTracks.size()) + " audio");
}

void markerChanges(const Sequence* a, const Sequence& b, std::vector<VersionDifference>& out) {
    // Markers have no ids: one is the same marker when everything about it is.
    std::vector<const Marker*> left, right;
    if (a)
        for (const Marker& m : a->markers) left.push_back(&m);
    for (const Marker& m : b.markers) right.push_back(&m);
    std::vector<bool> usedLeft(left.size()), usedRight(right.size());
    for (size_t i = 0; i < right.size(); ++i)
        for (size_t j = 0; j < left.size(); ++j)
            if (!usedLeft[j] && *left[j] == *right[i]) {
                usedLeft[j] = usedRight[i] = true;
                break;
            }
    // What is left on both sides at the same time with the same name was changed (its comment, colour...).
    for (size_t i = 0; i < right.size(); ++i) {
        if (usedRight[i]) continue;
        VersionDifference d;
        d.area = VersionDifference::MarkerArea;
        d.sequence = b.id;
        d.sequenceName = b.name;
        d.name = right[i]->name;
        d.at = right[i]->t;
        d.length = right[i]->duration;
        d.fps = b.fps;
        d.change = "Added";
        for (size_t j = 0; j < left.size(); ++j)
            if (!usedLeft[j] && left[j]->t == right[i]->t && left[j]->name == right[i]->name) {
                usedLeft[j] = true;
                d.change = "Changed";
                break;
            }
        usedRight[i] = true;
        out.push_back(d);
    }
    for (size_t j = 0; j < left.size(); ++j) {
        if (usedLeft[j]) continue;
        VersionDifference d;
        d.area = VersionDifference::MarkerArea;
        d.change = "Removed";
        d.sequence = b.id;
        d.sequenceName = b.name;
        d.name = left[j]->name;
        d.at = left[j]->t;
        d.length = left[j]->duration;
        d.fps = b.fps;
        out.push_back(d);
    }
    std::stable_sort(out.end() - std::count_if(out.begin(), out.end(), [&](const VersionDifference& d) {
                         return d.area == VersionDifference::MarkerArea && d.sequence == b.id;
                     }),
                     out.end(), [](const VersionDifference& x, const VersionDifference& y) { return x.at < y.at; });
}

void clipChanges(const Project& older, const Sequence& a, const Project& newer, const Sequence& b, std::vector<VersionDifference>& out) {
    for (const TimelineChange& c : compareSequences(older, a, newer, b)) {
        VersionDifference d;
        d.area = VersionDifference::ClipArea;
        d.change = changeKindName(c.kind);
        d.sequence = b.id;
        d.sequenceName = b.name;
        d.name = c.name;
        d.track = trackName(c.track);
        d.at = c.at;
        d.length = c.length;
        d.fps = b.fps;
        d.details = c.details;
        d.before = c.before;
        d.after = c.after;
        out.push_back(d);
    }
    // A clip renamed (which the timeline's own comparison leaves out: it is not a change of the cut).
    std::map<Id, std::string> was;
    for (TrackRef r : allTracks(a))
        for (const Clip& c : trackAt(a, r)->clips) was[c.id] = c.name;
    for (TrackRef r : allTracks(b))
        for (const Clip& c : trackAt(b, r)->clips) {
            const auto it = was.find(c.id);
            if (it == was.end() || it->second == c.name) continue;
            const std::string renamed = "renamed from " + it->second;
            const auto listed = std::find_if(out.begin(), out.end(), [&](const VersionDifference& d) {
                return d.area == VersionDifference::ClipArea && d.sequence == b.id && d.after == c.id;
            });
            if (listed != out.end()) {
                listed->details += (listed->details.empty() ? "" : ", ") + renamed;
                continue;
            }
            VersionDifference d;
            d.area = VersionDifference::ClipArea;
            d.change = changeKindName(ChangeKind::Changed);
            d.sequence = b.id;
            d.sequenceName = b.name;
            d.name = c.name;
            d.track = trackName(r);
            d.at = c.start;
            d.length = c.duration;
            d.fps = b.fps;
            d.details = renamed;
            d.before = d.after = c.id;
            out.push_back(d);
        }
}

// A sequence taken out or added, with how many clips it holds.
void wholeSequence(const Sequence& s, const char* change, std::vector<VersionDifference>& out) {
    VersionDifference d;
    d.area = VersionDifference::SequenceArea;
    d.change = change;
    d.sequence = s.id;
    d.sequenceName = s.name;
    d.name = s.name;
    d.fps = s.fps;
    size_t clips = 0;
    for (TrackRef r : allTracks(s)) clips += trackAt(s, r)->clips.size();
    d.details = std::to_string(clips) + (clips == 1 ? " clip" : " clips");
    out.push_back(d);
}

}  // namespace

std::vector<VersionDifference> compareProjectVersions(const Project& older, const Project& newer) {
    std::vector<VersionDifference> out;
    // Sequences: in the newer version's order, a removed one where it stood in the older version.
    std::set<Id> inNewer;
    for (const Sequence& s : newer.sequences) inNewer.insert(s.id);
    size_t olderAt = 0;
    auto removedUpTo = [&](Id stop) {
        for (; olderAt < older.sequences.size(); ++olderAt) {
            const Sequence& s = older.sequences[olderAt];
            if (s.id == stop) {
                ++olderAt;
                return;
            }
            if (!inNewer.count(s.id)) wholeSequence(s, "Removed", out);
        }
    };
    for (const Sequence& b : newer.sequences) {
        const Sequence* a = older.findSequence(b.id);
        if (a) removedUpTo(b.id);
        if (!a) {
            wholeSequence(b, "Added", out);
            continue;
        }
        sequenceChanges(*a, b, out);
        markerChanges(a, b, out);
        clipChanges(older, *a, newer, b, out);
    }
    removedUpTo(0);
    // Media, by id: brought in, taken out, or pointing at another file.
    for (const MediaItem& m : newer.media) {
        const MediaItem* was = older.findMedia(m.id);
        if (was && was->path == m.path && was->name == m.name) continue;
        VersionDifference d;
        d.area = VersionDifference::MediaArea;
        d.name = m.name;
        d.after = m.id;
        d.before = was ? was->id : 0;
        if (!was) {
            d.change = "Added";
            d.details = fileName(m.path);
        } else {
            d.change = "Changed";
            if (was->name != m.name) d.details = "renamed: " + was->name + " → " + m.name;
            if (uninterpretedPath(was->path) == uninterpretedPath(m.path) && was->path != m.path)
                d.details += std::string(d.details.empty() ? "" : "; ") + "interpreted differently";
            else if (was->path != m.path)
                d.details += std::string(d.details.empty() ? "" : "; ") + "relinked: " + fileName(was->path) + " → " + fileName(m.path);
        }
        out.push_back(d);
    }
    for (const MediaItem& m : older.media)
        if (!newer.findMedia(m.id)) {
            VersionDifference d;
            d.area = VersionDifference::MediaArea;
            d.change = "Removed";
            d.name = m.name;
            d.before = m.id;
            d.details = fileName(m.path);
            out.push_back(d);
        }
    // Anything else (effects inside clips are clips' changes; this is the project's own settings, bins, presets...).
    if (out.empty() && !(withoutMarks(older) == withoutMarks(newer))) {
        VersionDifference d;
        d.area = VersionDifference::OtherArea;
        d.change = "Changed";
        d.name = "Project";
        d.details = "settings, bins, presets or other details";
        out.push_back(d);
    }
    return out;
}

std::string describeVersionDifference(const VersionDifference& d) {
    std::string where;
    if (d.area == VersionDifference::ClipArea) where = d.sequenceName + " › " + d.track + " › " + d.name;
    else if (d.area == VersionDifference::MarkerArea) where = d.sequenceName + " › marker " + (d.name.empty() ? "(unnamed)" : d.name);
    else if (d.area == VersionDifference::SequenceArea) where = "sequence " + d.name;
    else if (d.area == VersionDifference::MediaArea) where = "media " + d.name;
    else where = d.name;
    std::string line = where + ": " + d.change;
    if (!d.details.empty()) line += " (" + d.details + ")";
    if (d.at >= 0) line += " at " + formatTimecode(d.at, d.fps);
    return line;
}

}  // namespace montage
