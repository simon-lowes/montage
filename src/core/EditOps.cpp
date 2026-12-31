#include "EditOps.h"

#include "Adr.h"

#include "ProjectIO.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "AudioChannels.h"
#include "Automation.h"
#include "CompositeGraph.h"
#include "Effects.h"
#include "GradeGraph.h"
#include "Numbers.h"
#include "TrackGroups.h"
#include "core/Numbers.h"
#include "render/Ofx.h"

namespace montage::edit {

namespace {

std::vector<Track>& listFor(Sequence& s, TrackKind k) { return k == TrackKind::Video ? s.videoTracks : s.audioTracks; }

void shiftParamKeys(Effect& e, FrameTime delta) {
    for (auto& [name, param] : e.params) {
        for (auto& k : param.keys) k.t += delta;
        if (!param.expr.empty()) param.exprFrom += delta;  // (its time counts on from where it was)
    }
}

bool editable(const Track* t) { return t && !t->locked; }

// Source-bound helpers for a clip (in source frames): what it plays, less the silent part of its first and last frame
// when its sound sits between frames.
double srcLow(const Clip& c) { return c.sourceIn + (c.reverse ? c.tail : c.head) * c.speed; }
double srcHigh(const Clip& c) { return c.sourceIn + c.sourceExtent() - (c.reverse ? c.head : c.tail) * c.speed; }

}  // namespace

// ---------------------------------------------------------------------------
// Lookup

std::optional<ClipLoc> locate(const Sequence& s, Id clipId) {
    for (TrackRef r : allTracks(s)) {
        const Track* t = trackAt(s, r);
        for (size_t i = 0; i < t->clips.size(); ++i)
            if (t->clips[i].id == clipId) return ClipLoc{r, i};
    }
    return std::nullopt;
}

Clip* clipById(Sequence& s, Id clipId) {
    auto loc = locate(s, clipId);
    if (!loc) return nullptr;
    return &trackAt(s, loc->track)->clips[loc->index];
}

const Clip* clipById(const Sequence& s, Id clipId) { return clipById(const_cast<Sequence&>(s), clipId); }

const Clip* clipAt(const Sequence& s, TrackRef r, FrameTime frame) {
    const Track* t = trackAt(s, r);
    if (!t) return nullptr;
    const auto it = std::partition_point(t->clips.begin(), t->clips.end(),
                                         [frame](const Clip& c) { return c.end() <= frame; });
    return (it != t->clips.end() && it->start <= frame) ? &*it : nullptr;
}

std::vector<Id> linkedClips(const Sequence& s, Id clipId) {
    const Clip* c = clipById(s, clipId);
    if (!c) return {};
    if (c->linkGroup == 0) return {clipId};
    std::vector<Id> out;
    for (TrackRef r : allTracks(s))
        for (const auto& other : trackAt(s, r)->clips)
            if (other.linkGroup == c->linkGroup) out.push_back(other.id);
    return out;
}

std::vector<Id> expandLinks(const Sequence& s, const std::vector<Id>& ids) {
    if (ids.empty()) return {};
    if (ids.size() == 1) return linkedClips(s, ids[0]);
    const std::vector<TrackRef> refs = allTracks(s);
    size_t total = 0;
    for (TrackRef r : refs) total += trackAt(s, r)->clips.size();
    std::unordered_map<Id, Id> groupOf;
    groupOf.reserve(total);
    std::vector<std::pair<Id, Id>> members;
    members.reserve(total);
    for (TrackRef r : refs) {
        for (const auto& c : trackAt(s, r)->clips) {
            groupOf.emplace(c.id, c.linkGroup);
            if (c.linkGroup != 0) members.emplace_back(c.linkGroup, c.id);
        }
    }
    auto byGroup = [](const std::pair<Id, Id>& a, const std::pair<Id, Id>& b) { return a.first < b.first; };
    std::stable_sort(members.begin(), members.end(), byGroup);
    std::vector<Id> out;
    out.reserve(ids.size());
    std::unordered_set<Id> seen;
    seen.reserve(ids.size() * 2);
    for (Id id : ids) {
        const auto it = groupOf.find(id);
        if (it == groupOf.end()) continue;
        if (it->second == 0) {
            if (seen.insert(id).second) out.push_back(id);
        } else {
            const auto [lo, hi] = std::equal_range(members.begin(), members.end(), std::pair<Id, Id>{it->second, 0}, byGroup);
            for (auto m = lo; m != hi; ++m)
                if (seen.insert(m->second).second) out.push_back(m->second);
        }
    }
    return out;
}

FrameTime sourceLimit(const Project& p, const Sequence& s, const Clip& c) {
    if (c.isGenerator()) return kInfiniteFrames;
    const MediaItem* m = p.findMedia(c.mediaId);
    if (!m) return kInfiniteFrames;
    if (m->kind == MediaKind::Sequence) {
        const Sequence* nested = p.findSequence(m->sequenceId);
        if (!nested) return kInfiniteFrames;
        // In this sequence's frames, as it plays (a 3 s graphic at 30 fps lasts 180 frames of a 60 fps sequence).
        return std::max<FrameTime>(1, wholeNumber(std::ceil(double(nested->duration()) * s.fpsValue() / nested->fpsValue() - 1e-6)));
    }
    return mediaFrames(*m, s);
}

bool trackEmpty(const Track& t, FrameTime a, FrameTime b, const std::vector<Id>& ignore) {
    for (const auto& c : t.clips) {
        if (std::find(ignore.begin(), ignore.end(), c.id) != ignore.end()) continue;
        if (c.start < b && c.end() > a) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Primitives

namespace {

// Restoration marks kept as text, a line each with its clip frame as field `field` (render/Restoration.h: Dust Spot
// Removal's spots, Paint's strokes), moved by delta frames as keys are.
void shiftFrameLines(std::string& text, int field, FrameTime delta) {
    if (text.empty()) return;
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream l(line);
        std::vector<std::string> words;
        for (std::string w; l >> w;) words.push_back(w);
        if (int(words.size()) > field) {
            char* end = nullptr;
            const long long f = std::strtoll(words[size_t(field)].c_str(), &end, 10);
            if (end && *end == 0) words[size_t(field)] = std::to_string(f + delta);
        }
        for (size_t i = 0; i < words.size(); ++i) out << (i ? " " : "") << words[i];
        out << '\n';
    }
    text = out.str();
}

}  // namespace

void shiftKeyframes(Clip& c, FrameTime delta) {
    if (delta == 0) return;
    shiftParamKeys(c.motion, delta);
    shiftParamKeys(c.audio, delta);
    shiftParamKeys(c.generator, delta);
    shiftParamKeys(c.timing, delta);
    for (auto& e : c.effects) shiftParamKeys(e, delta);
    for (auto& e : c.effects) {
        auto spots = e.strings.find("spots"), strokes = e.strings.find("strokes");
        if (e.type == "dust_spots" && spots != e.strings.end()) shiftFrameLines(spots->second, 0, delta);
        if (e.type == "paint" && strokes != e.strings.end()) shiftFrameLines(strokes->second, 1, delta);
    }
    // An OGraf graphic's keyed data (render/OGraf.h), its keys staying on their pictures.
    if (auto k = c.generator.strings.find("dataKeys"); c.generator.type == "ograf" && k != c.generator.strings.end()) {
        QJsonObject keys = QJsonDocument::fromJson(QByteArray::fromStdString(k->second)).object();
        for (auto f = keys.begin(); f != keys.end(); ++f) {
            QJsonArray list = f.value().toArray();
            for (qsizetype i = 0; i < list.size(); ++i) {
                QJsonObject key = list[i].toObject();
                key["frame"] = double(roundedNumber(key.value("frame").toDouble()) + delta);
                list[i] = key;
            }
            f.value() = list;
        }
        k->second = QJsonDocument(keys).toJson(QJsonDocument::Compact).toStdString();
    }
    for (auto& [target, e] : c.trims) shiftParamKeys(e, delta);
    // Its compositing nodes', with a media input's frame and a Track node's reference frame kept where they were.
    for (CompositeNode& n : c.composite.nodes) {
        for (auto& e : n.effects) shiftParamKeys(e, delta);
        shiftParamKeys(n.generator, delta);
        // (Below 0 when the head is drawn out before the media's first frame: the media starts that far into the clip;
        // a tracking reference below 0 when the head is trimmed past it, so drawing the head back out restores both.)
        if (n.kind == "input" && n.source == "media") n.offset -= double(delta);
        if (Effect* st = n.kind == "track" ? compositeSettings(n) : nullptr; st && st->params.count("reference"))
            st->params["reference"].value += double(delta);
    }
}

Clip subClip(const Clip& c, FrameTime from, FrameTime to) {
    Clip out = c;
    from = std::clamp(from, c.start, c.end());
    to = std::clamp(to, from, c.end());
    out.start = from;
    out.duration = std::max<FrameTime>(1, to - from);
    if (c.reverse)
        out.sourceIn = c.sourceIn + double(c.end() - to) * c.speed;
    else
        out.sourceIn = c.sourceIn + c.sourceOffset(double(from - c.start));  // follows a speed ramp
    shiftKeyframes(out, -(from - c.start));
    // A part that no longer starts (ends) where the clip did loses its entrance (exit) animation.
    if (from > c.start) out.animIn = {}, out.head = 0;
    if (to < c.end()) out.animOut = {}, out.tail = 0;
    return out;
}

void normalize(Track& t) {
    std::stable_sort(t.clips.begin(), t.clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
    auto find = [&](Id id) -> const Clip* {
        if (id == 0) return nullptr;
        for (const auto& c : t.clips)
            if (c.id == id) return &c;
        return nullptr;
    };
    std::vector<Transition> kept;
    for (auto& tr : t.transitions) {
        const Clip* a = find(tr.clipA);
        const Clip* b = find(tr.clipB);
        if (tr.clipA && !a) continue;
        if (tr.clipB && !b) continue;
        if (!a && !b) continue;
        if (a && b && a->end() != b->start) continue;
        // Keep transitions no longer than the clips they join.
        // A centred transition may reach half its length into each clip; a
        // one-sided fade lives entirely inside its clip.
        FrameTime maxDur = std::numeric_limits<FrameTime>::max();
        const FrameTime k = (a && b) ? 2 : 1;
        if (a) maxDur = std::min(maxDur, a->duration * k);
        if (b) maxDur = std::min(maxDur, b->duration * k);
        tr.duration = std::clamp<FrameTime>(tr.duration, 1, maxDur);
        // Drop duplicates for the same edit point.
        bool dup = std::any_of(kept.begin(), kept.end(),
                               [&](const Transition& k) { return k.clipA == tr.clipA && k.clipB == tr.clipB; });
        if (!dup) kept.push_back(tr);
    }
    t.transitions = std::move(kept);
}

Id splitClip(Project& p, Track& t, size_t index, FrameTime frame) {
    if (index >= t.clips.size()) return 0;
    Clip orig = t.clips[index];
    if (frame <= orig.start || frame >= orig.end()) return 0;
    Clip left = subClip(orig, orig.start, frame);
    Clip right = subClip(orig, frame, orig.end());
    right.id = p.newId();
    freshCompositeIds(p, right);
    // Linked partners split at the same frame should stay linked to each
    // other but not to the left halves; callers splitting several tracks
    // fix up link groups (see razorAll). A single split keeps the group.
    t.clips[index] = left;
    t.clips.insert(t.clips.begin() + long(index) + 1, right);
    // The transition at the original out-edge now belongs to the right part.
    for (auto& tr : t.transitions)
        if (tr.clipA == orig.id) tr.clipA = right.id;
    return right.id;
}

void clearRange(Project& p, Track& t, FrameTime a, FrameTime b) {
    if (b <= a) return;
    std::vector<Clip> out;
    out.reserve(t.clips.size() + 1);
    for (const auto& c : t.clips) {
        if (c.end() <= a || c.start >= b) {
            out.push_back(c);
            continue;
        }
        if (c.start < a) {
            Clip left = subClip(c, c.start, a);
            out.push_back(left);
        }
        if (c.end() > b) {
            Clip right = subClip(c, b, c.end());
            if (c.start < a) {
                right.id = p.newId();  // the left part kept the id
                freshCompositeIds(p, right);
                for (auto& tr : t.transitions)
                    if (tr.clipA == c.id) tr.clipA = right.id;
            }
            out.push_back(right);
        }
    }
    t.clips = std::move(out);
    normalize(t);
}

std::vector<TrackRef> rippleTracks(const Sequence& s, const std::vector<TrackRef>& primary) {
    std::vector<TrackRef> out = primary;
    for (TrackRef r : allTracks(s)) {
        if (std::find(out.begin(), out.end(), r) != out.end()) continue;
        const Track* t = trackAt(s, r);
        if (t && t->syncLock && !t->locked) out.push_back(r);
    }
    return out;
}

void rippleOpen(Project& p, Sequence& s, FrameTime at, FrameTime len, const std::vector<TrackRef>& tracks) {
    if (len <= 0) return;
    for (TrackRef r : tracks) {
        Track* t = trackAt(s, r);
        if (!editable(t)) continue;
        for (size_t i = 0; i < t->clips.size(); ++i) {
            if (t->clips[i].start < at && t->clips[i].end() > at) {
                splitClip(p, *t, i, at);
                break;
            }
        }
        for (auto& c : t->clips)
            if (c.start >= at) c.start += len;
        normalize(*t);
    }
}

// Shift every clip starting at or after `at` by delta on the given tracks.
// For negative deltas a track is skipped if it has content in [at+delta, at).
static void rippleShift(Sequence& s, const std::vector<TrackRef>& tracks, const std::vector<TrackRef>& primary,
                        FrameTime at, FrameTime delta, const std::vector<Id>& ignore = {}) {
    if (delta == 0) return;
    for (TrackRef r : tracks) {
        Track* t = trackAt(s, r);
        if (!editable(t)) continue;
        bool isPrimary = std::find(primary.begin(), primary.end(), r) != primary.end();
        if (delta < 0 && !isPrimary && !trackEmpty(*t, at + delta, at, ignore)) continue;
        if (delta < 0 && isPrimary) {
            // Never collide on the primary track either: limit is checked by callers.
        }
        for (auto& c : t->clips) {
            if (std::find(ignore.begin(), ignore.end(), c.id) != ignore.end()) continue;
            if (c.start >= at) c.start += delta;
        }
        normalize(*t);
    }
}

// ---------------------------------------------------------------------------
// Edits

Result overwrite(Project& p, Sequence& s, TrackRef r, Clip clip) {
    Track* t = trackAt(s, r);
    if (!t) return Result::fail("No such track");
    if (t->locked) return Result::fail("Track is locked");
    if (clip.start < 0) return Result::fail("Clip would start before 0");
    if (clip.id == 0) clip.id = p.newId();
    // A copy of a clip with compositing nodes gets its own (each node's id owns its effects).
    if (std::any_of(clip.composite.nodes.begin(), clip.composite.nodes.end(), [&](const CompositeNode& n) { return compositeNodeByOwner(s, n.id); }))
        freshCompositeIds(p, clip);
    clearRange(p, *t, clip.start, clip.end());
    Id id = clip.id;
    t->clips.push_back(std::move(clip));
    normalize(*t);
    Result res;
    res.created.push_back(id);
    return res;
}

Result insert(Project& p, Sequence& s, TrackRef r, Clip clip) {
    Track* t = trackAt(s, r);
    if (!t) return Result::fail("No such track");
    if (t->locked) return Result::fail("Track is locked");
    rippleOpen(p, s, clip.start, clip.duration, rippleTracks(s, {r}));
    return overwrite(p, s, r, std::move(clip));
}

Result placeMedia(Project& p, Sequence& s, Id mediaId, FrameTime at, double srcIn, double srcOut,
                  TrackRef videoTrack, TrackRef audioTrack, bool insertMode, bool useVideo, bool useAudio) {
    const MediaItem* m = p.findMedia(mediaId);
    if (!m) return Result::fail("Unknown media");
    bool wantVideo = m->hasVideo || m->kind == MediaKind::Image || m->kind == MediaKind::Sequence;
    bool wantAudio = m->hasAudio && m->kind != MediaKind::Image;
    if (m->kind == MediaKind::Sequence) {
        const Sequence* nested = p.findSequence(m->sequenceId);
        wantAudio = nested && std::any_of(nested->audioTracks.begin(), nested->audioTracks.end(),
                                          [](const Track& t) { return !t.clips.empty(); });
    }
    if ((wantVideo || wantAudio) && !(wantVideo && useVideo) && !(wantAudio && useAudio))
        return Result::fail(useVideo ? "The media has no picture (Video Only)" : "The media has no sound (Audio Only)");
    wantVideo = wantVideo && useVideo;
    wantAudio = wantAudio && useAudio;
    Track* vt = trackAt(s, videoTrack);
    Track* at_ = trackAt(s, audioTrack);
    if (wantVideo && !editable(vt)) wantVideo = false;
    if (wantAudio && !editable(at_)) wantAudio = false;
    if (!wantVideo && !wantAudio) return Result::fail("No unlocked target track for this media");

    Clip base = makeClip(p, *m, TrackKind::Video, s);
    FrameTime limit = sourceLimit(p, s, base);
    srcIn = std::max(0.0, srcIn);
    if (srcOut < 0 || srcOut > double(limit)) srcOut = limit >= kInfiniteFrames ? srcIn + double(base.duration) : double(limit);
    FrameTime len = std::max<FrameTime>(1, FrameTime(std::llround(srcOut - srcIn)));
    base.sourceIn = srcIn;
    base.duration = len;
    base.start = std::max<FrameTime>(0, at);

    std::vector<TrackRef> targets;
    if (wantVideo) targets.push_back(videoTrack);
    if (wantAudio) targets.push_back(audioTrack);
    if (insertMode) rippleOpen(p, s, base.start, len, rippleTracks(s, targets));

    Result res;
    Id group = (wantVideo && wantAudio) ? p.newId() : 0;
    if (wantVideo) {
        Clip v = base;
        v.id = p.newId();
        v.linkGroup = group;
        // 360° footage in a flat sequence comes in as a view out of the sphere (Reframe 360°), not a stretched panorama.
        if ((m->projection == "equirect" || m->projection == "vr180") && !s.spherical) v.effects.push_back(makeEffect(p, "reframe_360"));
        Result r = overwrite(p, s, videoTrack, v);
        res.created.insert(res.created.end(), r.created.begin(), r.created.end());
    }
    if (wantAudio) {
        Clip a = base;
        a.id = p.newId();
        a.linkGroup = group;
        a.channels = newClipChannels(*m);
        Result r = overwrite(p, s, audioTrack, a);
        res.created.insert(res.created.end(), r.created.begin(), r.created.end());
        // Media set to take its channels apart: a clip per channel or pair, on the tracks below.
        if (r.ok && (m->audioChannelMode == kChannelsMono || m->audioChannelMode == kChannelsPairs) && sourceChannelCount(*m) > 1) {
            const bool pairs = m->audioChannelMode == kChannelsPairs;
            const Result split = splitAudioChannels(p, s, a.id, pairs);
            res.created.insert(res.created.end(), split.created.begin(), split.created.end());
        }
    }
    return res;
}

// A dry run of placing the media range on new tracks of a copy: how long the edit is and which kinds it puts down.
namespace {
struct Placed {
    Result result;
    FrameTime length = 1;
    bool video = false, audio = false;
};
Placed dryPlace(const Project& p, const Sequence& s, Id mediaId, FrameTime at, double srcIn, double srcOut, bool useVideo,
                bool useAudio) {
    Project tp = p;
    Sequence ts = s;
    const TrackRef dv = addTrack(tp, ts, TrackKind::Video), da = addTrack(tp, ts, TrackKind::Audio);
    Placed out;
    out.result = placeMedia(tp, ts, mediaId, std::max<FrameTime>(0, at), srcIn, srcOut, dv, da, false, useVideo, useAudio);
    for (Id id : out.result.created)
        if (const Clip* c = clipById(ts, id)) out.length = std::max(out.length, c->duration);
    out.video = !trackAt(ts, dv)->clips.empty();
    out.audio = !trackAt(ts, da)->clips.empty();
    return out;
}
}  // namespace

Result placeOnTop(Project& p, Sequence& s, Id mediaId, FrameTime at, double srcIn, double srcOut, TrackRef videoTrack,
                  TrackRef audioTrack, bool useVideo, bool useAudio) {
    const Placed dry = dryPlace(p, s, mediaId, at, srcIn, srcOut, useVideo, useAudio);
    if (!dry.result.ok) return dry.result;
    at = std::max<FrameTime>(0, at);
    auto freeTrack = [&](TrackKind kind, int from) {
        const auto& list = listFor(s, kind);
        for (int i = std::max(0, from); i < int(list.size()); ++i)
            if (!list[size_t(i)].locked && trackEmpty(list[size_t(i)], at, at + dry.length)) return TrackRef{kind, i};
        return addTrack(p, s, kind);
    };
    if (dry.video) videoTrack = freeTrack(TrackKind::Video, videoTrack.index + 1);
    if (dry.audio) audioTrack = freeTrack(TrackKind::Audio, audioTrack.index);
    return placeMedia(p, s, mediaId, at, srcIn, srcOut, videoTrack, audioTrack, false, useVideo, useAudio);
}

Result rippleOverwrite(Project& p, Sequence& s, Id clipId, Id mediaId, double srcIn, double srcOut, TrackRef videoTrack,
                       TrackRef audioTrack, bool useVideo, bool useAudio) {
    if (!clipById(s, clipId)) return Result::fail("Unknown clip");
    if (!useVideo && !useAudio) useVideo = useAudio = true;
    // The clip and its links, of the kinds edited (Video Only leaves the sound there, Audio Only the picture).
    std::vector<Id> replaced;
    bool kept = false;  // a linked clip of the other kind stays
    for (Id id : linkedClips(s, clipId))
        if (auto loc = locate(s, id)) {
            if (loc->track.kind == TrackKind::Video ? useVideo : useAudio) replaced.push_back(id);
            else kept = true;
        }
    if (replaced.empty()) return Result::fail(useVideo ? "No picture there to replace (Video Only)" : "No sound there to replace (Audio Only)");
    const Clip* c = clipById(s, std::find(replaced.begin(), replaced.end(), clipId) != replaced.end() ? clipId : replaced.front());
    const FrameTime a = c->start, b = c->end();
    const Placed dry = dryPlace(p, s, mediaId, a, srcIn, srcOut, useVideo, useAudio);
    if (!dry.result.ok) return dry.result;
    // The replaced clips' tracks close up or open by the difference after the old end; other sync-locked tracks
    // follow where they can (a clip across the old end stays put).
    std::vector<TrackRef> primary;
    for (Id id : replaced)
        if (auto loc = locate(s, id); loc && std::find(primary.begin(), primary.end(), loc->track) == primary.end())
            primary.push_back(loc->track);
    Result r = removeClips(p, s, replaced, false);
    if (!r.ok) return r;
    // With the other kind kept, a shorter clip leaves a gap rather than pulling what follows out of sync with it.
    const FrameTime delta = dry.length - (b - a);
    rippleShift(s, rippleTracks(s, primary), primary, b, kept ? std::max<FrameTime>(0, delta) : delta);
    return placeMedia(p, s, mediaId, a, srcIn, srcOut, videoTrack, audioTrack, false, useVideo, useAudio);
}

const std::vector<std::string> kStandardRoles{"Dialogue", "Music", "Effects"};

std::vector<std::string> sequenceRoles(const Sequence& s) {
    std::vector<std::string> out = kStandardRoles;
    for (const Track& t : s.audioTracks)
        for (const Clip& c : t.clips)
            if (!c.role.empty() && std::find(out.begin(), out.end(), c.role) == out.end()) out.push_back(c.role);
    for (const std::string& r : s.mutedRoles)
        if (std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
    return out;
}

int setClipRole(Sequence& s, const std::vector<Id>& clips, const std::string& role) {
    std::vector<Id> ids;
    for (Id id : clips)
        for (Id l : linkedClips(s, id))
            if (std::find(ids.begin(), ids.end(), l) == ids.end()) ids.push_back(l);
    int changed = 0;
    for (Track& t : s.audioTracks)
        for (Clip& c : t.clips)
            if (std::find(ids.begin(), ids.end(), c.id) != ids.end() && c.role != role) {
                c.role = role;
                ++changed;
            }
    return changed;
}

int lipSyncToTrack(Project& p, Sequence& s, int audioTrack) {
    if (audioTrack < 0 || audioTrack >= int(s.audioTracks.size())) return 0;
    const Track& sound = s.audioTracks[size_t(audioTrack)];
    const std::string id = std::to_string(sound.id);
    int changed = 0;
    for (Track& t : s.videoTracks)
        for (Clip& c : t.clips) {
            if (c.isGenerator() || !c.mediaId) continue;
            const bool heard = std::any_of(sound.clips.begin(), sound.clips.end(),
                                           [&](const Clip& a) { return a.start < c.end() && c.start < a.end(); });
            if (!heard) continue;
            auto it = std::find_if(c.effects.begin(), c.effects.end(), [](const Effect& e) { return e.type == "lip_sync"; });
            if (it == c.effects.end()) {
                Effect e = makeEffect(p, "lip_sync");
                e.strings["track"] = id;
                c.effects.push_back(std::move(e));
            } else if (it->s("track") != id || !it->enabled) {
                it->strings["track"] = id;
                it->enabled = true;
            } else {
                continue;
            }
            ++changed;
        }
    return changed;
}

bool roleMuted(const Sequence& s, const std::string& role) {
    return !role.empty() && std::find(s.mutedRoles.begin(), s.mutedRoles.end(), role) != s.mutedRoles.end();
}

void setRoleMuted(Sequence& s, const std::string& role, bool muted) {
    if (role.empty() || roleMuted(s, role) == muted) return;
    if (muted)
        s.mutedRoles.push_back(role);
    else
        std::erase(s.mutedRoles, role);
}

std::vector<FrameUse> sourceFrameUses(const Sequence& s, Id mediaId, double srcFrame) {
    std::vector<FrameUse> out;
    for (TrackRef r : allTracks(s)) {
        const Track* t = trackAt(s, r);
        for (const Clip& c : t->clips) {
            if (!c.enabled || c.mediaId != mediaId || c.isGenerator()) continue;
            if (!c.ramped()) {
                // A straight clip plays a straight stretch of the source: skip it when the frame is outside.
                double a = c.sourceFrameAt(c.start), b = c.sourceFrameAt(c.end() - 1);
                if (a > b) std::swap(a, b);
                if (srcFrame < a - 1 || srcFrame > b + 1 + c.speed) continue;
            }
            FrameTime best = -1;
            double bestDist = 1e300, step = 1;
            for (FrameTime f = c.start; f < c.end(); ++f) {
                const double here = c.sourceFrameAt(f), d = std::fabs(here - srcFrame);
                if (d < bestDist) {
                    bestDist = d;
                    best = f;
                    step = std::max(1.0, std::fabs(c.sourceFrameAt(f + 1) - here));
                }
            }
            if (best >= 0 && bestDist < step) out.push_back({c.id, r, best});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const FrameUse& a, const FrameUse& b) { return a.at < b.at; });
    return out;
}

namespace {
// `t` in frames of `s`; returns the media and its frame in frames of `s` (times `toTop` for the top sequence).
std::optional<SourceMatch> matchSourceIn(const Project& p, const Sequence& s, double t, int depth, int onlyTrack) {
    if (depth > 8) return std::nullopt;
    for (int i = int(s.videoTracks.size()) - 1; i >= 0; --i) {
        if (onlyTrack >= 0 ? i != onlyTrack : s.videoTracks[size_t(i)].muted) continue;
        const Clip* c = clipAt(s, {TrackKind::Video, i}, wholeNumber(std::floor(t + 1e-6)));
        if (!c || !c->enabled || c->isGenerator()) continue;
        const MediaItem* m = p.findMedia(c->mediaId);
        if (!m) continue;
        const double src = c->sourceFrameAt(wholeNumber(std::floor(t + 1e-6)));
        if (m->kind != MediaKind::Sequence) return SourceMatch{m->id, src, c->id};
        const Sequence* nested = p.findSequence(m->sequenceId);
        if (!nested || nested->id == s.id) continue;
        // Into the nested sequence, at its own frame rate; a multicam only through the angle shown.
        const double k = nested->fpsValue() / s.fpsValue();
        const int angle = nested->multicam ? std::clamp(c->angle, 0, std::max(0, int(nested->videoTracks.size()) - 1)) : -1;
        if (auto inner = matchSourceIn(p, *nested, src * k, depth + 1, angle)) {
            inner->frame /= k;
            inner->clip = c->id;
            return inner;
        }
    }
    return std::nullopt;
}
}  // namespace

std::optional<SourceMatch> matchSource(const Project& p, const Sequence& s, FrameTime t) {
    return matchSourceIn(p, s, double(t), 0, -1);
}

FrameTime nearestEdit(const Sequence& s, TrackRef t, FrameTime frame) {
    FrameTime best = frame, dist = std::numeric_limits<FrameTime>::max();
    if (const Track* tr = trackAt(s, t))
        for (const Clip& c : tr->clips)
            for (FrameTime e : {c.start, c.end()})
                if (std::llabs(e - frame) < dist) dist = std::llabs(e - frame), best = e;
    return best;
}

Result razor(Project& p, Sequence& s, TrackRef r, FrameTime frame) {
    Track* t = trackAt(s, r);
    if (!editable(t)) return Result::fail("Track is locked");
    for (size_t i = 0; i < t->clips.size(); ++i) {
        if (t->clips[i].start < frame && t->clips[i].end() > frame) {
            Id right = splitClip(p, *t, i, frame);
            normalize(*t);
            Result res;
            res.created.push_back(right);
            return res;
        }
    }
    return Result::fail("No clip under the playhead");
}

Result razorAll(Project& p, Sequence& s, FrameTime frame) {
    Result res;
    // Splitting linked clips together: right halves get a fresh shared group.
    std::map<Id, Id> regroup;
    for (TrackRef r : allTracks(s)) {
        Track* t = trackAt(s, r);
        if (!editable(t)) continue;
        for (size_t i = 0; i < t->clips.size(); ++i) {
            if (t->clips[i].start < frame && t->clips[i].end() > frame) {
                Id group = t->clips[i].linkGroup;
                Id right = splitClip(p, *t, i, frame);
                if (group) {
                    auto it = regroup.find(group);
                    if (it == regroup.end()) it = regroup.emplace(group, p.newId()).first;
                    for (auto& c : t->clips)
                        if (c.id == right) c.linkGroup = it->second;
                }
                res.created.push_back(right);
                break;
            }
        }
        normalize(*t);
    }
    if (res.created.empty()) return Result::fail("No clips under the playhead");
    return res;
}

Result stripSilence(Project& p, Sequence& s, const std::map<Id, std::vector<std::pair<FrameTime, FrameTime>>>& keep, bool withLinked) {
    // Clips keyed together (linked to each other, cut with their links) are one unit: a moment is silent where one of
    // them runs and none of them has sound.
    struct Unit {
        std::vector<Id> keyed, targets;
    };
    std::vector<Unit> units;
    for (const auto& [id, ranges] : keep) {
        if (!clipById(s, id)) return Result::fail("No such clip");
        std::vector<Id> mine{id};
        if (withLinked)
            for (Id l : linkedClips(s, id))
                if (std::find(mine.begin(), mine.end(), l) == mine.end()) mine.push_back(l);
        Unit* into = nullptr;
        for (Unit& u : units)
            if (std::any_of(mine.begin(), mine.end(), [&](Id x) { return std::find(u.targets.begin(), u.targets.end(), x) != u.targets.end(); }))
                into = &u;
        if (!into) into = &units.emplace_back();
        into->keyed.push_back(id);
        for (Id x : mine)
            if (std::find(into->targets.begin(), into->targets.end(), x) == into->targets.end()) into->targets.push_back(x);
    }
    std::set<Id> drop;
    for (const Unit& u : units) {
        std::vector<std::pair<FrameTime, FrameTime>> spans, sound;
        std::set<FrameTime> cuts;
        for (Id k : u.keyed) {
            const Clip* c = clipById(s, k);
            spans.emplace_back(c->start, c->end());
            cuts.insert(c->start), cuts.insert(c->end());
            for (const auto& [a, b] : keep.at(k)) sound.emplace_back(a, b), cuts.insert(a), cuts.insert(b);
        }
        auto within = [](const std::vector<std::pair<FrameTime, FrameTime>>& rs, FrameTime a, FrameTime b) {
            return std::any_of(rs.begin(), rs.end(), [&](const auto& r) { return r.first <= a && b <= r.second; });
        };
        // Each target cut at every edge inside it; then its pieces where a keyed clip runs and none has sound go.
        struct Piece {
            TrackRef track;
            Id id;
        };
        std::vector<Piece> pieces;
        for (Id tid : u.targets) {
            const auto where = locate(s, tid);
            Track* t = where ? trackAt(s, where->track) : nullptr;
            if (!t) continue;
            if (!editable(t)) return Result::fail("The clip's track is locked");
            const Clip* tc = clipById(s, tid);
            const FrameTime ta = tc->start, tb = tc->end();
            for (FrameTime e : cuts) {
                if (e <= ta || e >= tb) continue;
                for (size_t i = 0; i < t->clips.size(); ++i)
                    if (t->clips[i].start < e && t->clips[i].end() > e) {
                        splitClip(p, *t, i, e);
                        break;
                    }
                normalize(*t);
            }
            for (const Clip& k : t->clips) {
                if (k.start < ta || k.end() > tb) continue;
                pieces.push_back({where->track, k.id});
                // (a piece covers a whole number of stretches between cuts, so it is silent through and through or not)
                if (within(spans, k.start, k.end()) && !within(sound, k.start, k.end())) drop.insert(k.id);
            }
        }
        // Cut with their links, the pieces starting together are linked to each other (the first ones keep their
        // group); left whole, the links stay as they were.
        if (withLinked) {
            FrameTime first = std::numeric_limits<FrameTime>::max();
            for (const Piece& pc : pieces) first = std::min(first, clipById(s, pc.id)->start);
            std::map<FrameTime, Id> regroup;
            for (const Piece& pc : pieces) {
                Clip* c = clipById(s, pc.id);
                if (!c->linkGroup || c->start == first) continue;
                auto it = regroup.find(c->start);
                if (it == regroup.end()) it = regroup.emplace(c->start, p.newId()).first;
                c->linkGroup = it->second;
            }
        }
    }
    if (drop.empty()) return Result::fail("No silence to strip");
    Result r = removeClips(p, s, std::vector<Id>(drop.begin(), drop.end()), false);
    if (r.ok) r.applied = FrameTime(drop.size());
    return r;
}

Result removeClips(Project& p, Sequence& s, const std::vector<Id>& ids, bool ripple) {
    (void)p;
    struct Removed {
        TrackRef track;
        FrameTime a, b;
    };
    std::vector<Removed> removed;
    for (Id id : ids) {
        auto loc = locate(s, id);
        if (!loc) continue;
        Track* t = trackAt(s, loc->track);
        if (t->locked) continue;
        const Clip& c = t->clips[loc->index];
        removed.push_back({loc->track, c.start, c.end()});
        t->clips.erase(t->clips.begin() + long(loc->index));
        normalize(*t);
    }
    if (removed.empty()) return Result::fail("Nothing to delete");
    if (!ripple) return {};

    // Merge removed intervals and close each gap, right to left.
    std::vector<std::pair<FrameTime, FrameTime>> intervals;
    for (const auto& r : removed) intervals.push_back({r.a, r.b});
    std::sort(intervals.begin(), intervals.end());
    std::vector<std::pair<FrameTime, FrameTime>> merged;
    for (const auto& iv : intervals) {
        if (!merged.empty() && iv.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, iv.second);
        else
            merged.push_back(iv);
    }
    std::vector<TrackRef> primary;
    for (const auto& r : removed)
        if (std::find(primary.begin(), primary.end(), r.track) == primary.end()) primary.push_back(r.track);
    for (auto it = merged.rbegin(); it != merged.rend(); ++it) {
        auto [a, b] = *it;
        // Every affected track moves by the same amount so linked clips stay in
        // sync: the gap length, limited by the free space on each primary track
        // (linked clips of different lengths leave different gaps).
        FrameTime len = b - a;
        for (TrackRef r : primary) {
            const Track* t = trackAt(s, r);
            for (const auto& c : t->clips)
                if (c.end() > a) len = std::min(len, std::max<FrameTime>(0, c.start - a));
        }
        if (len <= 0) continue;
        for (TrackRef r : rippleTracks(s, primary)) {
            Track* t = trackAt(s, r);
            if (!editable(t) || !trackEmpty(*t, a, a + len)) continue;
            for (auto& c : t->clips)
                if (c.start >= a) c.start -= len;
            normalize(*t);
        }
    }
    return {};
}

Result moveClips(Project& p, Sequence& s, const std::vector<Id>& ids, FrameTime delta, int videoTrackDelta,
                 int audioTrackDelta, bool insertMode) {
    struct Moving {
        TrackRef from, to;
        Clip clip;
    };
    std::vector<Moving> moving;
    for (Id id : ids) {
        auto loc = locate(s, id);
        if (!loc) continue;
        Track* t = trackAt(s, loc->track);
        if (t->locked) return Result::fail("Clip is on a locked track");
        Moving m;
        m.from = loc->track;
        m.to = loc->track;
        m.to.index += loc->track.kind == TrackKind::Video ? videoTrackDelta : audioTrackDelta;
        m.clip = t->clips[loc->index];
        Track* dest = trackAt(s, m.to);
        if (!dest) return Result::fail("Target track does not exist");
        if (dest->locked) return Result::fail("Target track is locked");
        if (m.clip.start + delta < 0) delta = -m.clip.start;
        moving.push_back(std::move(m));
    }
    if (moving.empty()) return Result::fail("Nothing to move");
    for (const auto& m : moving)
        if (m.clip.start + delta < 0) return Result::fail("Clips would move before 0");

    // Carry transitions whose clips all move to the same destination track.
    std::vector<std::pair<TrackRef, Transition>> carried;
    std::set<Id> movingIds;
    for (const auto& m : moving) movingIds.insert(m.clip.id);
    for (const auto& m : moving) {
        Track* t = trackAt(s, m.from);
        for (const auto& tr : t->transitions) {
            bool aOk = tr.clipA == 0 || movingIds.count(tr.clipA);
            bool bOk = tr.clipB == 0 || movingIds.count(tr.clipB);
            bool involves = tr.clipA == m.clip.id || tr.clipB == m.clip.id;
            if (involves && aOk && bOk) {
                bool already = std::any_of(carried.begin(), carried.end(),
                                           [&](const auto& c) { return c.second.id == tr.id; });
                if (!already) carried.push_back({m.to, tr});
            }
        }
    }

    // Lift the clips out.
    for (const auto& m : moving) {
        Track* t = trackAt(s, m.from);
        t->clips.erase(std::remove_if(t->clips.begin(), t->clips.end(), [&](const Clip& c) { return c.id == m.clip.id; }),
                       t->clips.end());
        normalize(*t);
    }

    if (insertMode) {
        FrameTime lo = std::numeric_limits<FrameTime>::max(), hi = 0;
        std::vector<TrackRef> dests;
        for (const auto& m : moving) {
            lo = std::min(lo, m.clip.start + delta);
            hi = std::max(hi, m.clip.end() + delta);
            if (std::find(dests.begin(), dests.end(), m.to) == dests.end()) dests.push_back(m.to);
        }
        rippleOpen(p, s, lo, hi - lo, rippleTracks(s, dests));
    }

    for (auto& m : moving) {
        m.clip.start += delta;
        Track* dest = trackAt(s, m.to);
        clearRange(p, *dest, m.clip.start, m.clip.end());
        dest->clips.push_back(m.clip);
        normalize(*dest);
    }
    for (auto& [ref, tr] : carried) {
        Track* dest = trackAt(s, ref);
        dest->transitions.push_back(tr);
        normalize(*dest);
    }
    Result res;
    res.applied = delta;
    return res;
}

namespace {

// Clamp a trim delta so the clip stays within its source and neighbours.
FrameTime clampTrim(const Project& p, const Sequence& s, const Track& t, size_t idx, Edge edge, FrameTime delta,
                    TrimMode mode) {
    const Clip& c = t.clips[idx];
    FrameTime limit = sourceLimit(p, s, c);
    double lim = double(limit);
    if (edge == Edge::Out) {
        // New duration must be >= 1.
        delta = std::max<FrameTime>(delta, 1 - c.duration);
        if (limit < kInfiniteFrames) {
            if (!c.reverse) {
                // A held frame (0 % speed) uses no more source however long it gets.
                const double sp = c.speedAt(double(c.duration));
                if (sp > 1e-9) delta = std::min<FrameTime>(delta, wholeNumber(std::floor((lim - srcHigh(c)) / sp + 1e-6)));
            } else {
                double maxExtra = srcLow(c) / c.speed;
                delta = std::min<FrameTime>(delta, wholeNumber(std::floor(maxExtra + 1e-6)));
            }
        }
        if (mode == TrimMode::Normal && delta > 0 && idx + 1 < t.clips.size())
            delta = std::min<FrameTime>(delta, t.clips[idx + 1].start - c.end());
    } else {
        // In edge: positive delta shortens the clip.
        delta = std::min<FrameTime>(delta, c.duration - 1);
        if (limit < kInfiniteFrames || !c.reverse) {
            if (!c.reverse) {
                const double sp = c.speedAt(0);  // how far we can extend backwards (held frames: any way)
                if (sp > 1e-9) delta = std::max<FrameTime>(delta, -wholeNumber(std::floor(srcLow(c) / sp + 1e-6)));
            } else {
                double maxBack = (lim - srcHigh(c)) / c.speed;
                delta = std::max<FrameTime>(delta, -wholeNumber(std::floor(maxBack + 1e-6)));
            }
        }
        if (mode == TrimMode::Normal && delta < 0) {
            FrameTime prevEnd = idx > 0 ? t.clips[idx - 1].end() : 0;
            delta = std::max<FrameTime>(delta, prevEnd - c.start);
        }
    }
    return delta;
}

void applyTrim(Clip& c, Edge edge, FrameTime delta, TrimMode mode) {
    // A trimmed edge lands on a frame: the sound placed to the sample there (head or tail) no longer applies, as when
    // a clip is split.
    if (delta != 0) (edge == Edge::Out ? c.tail : c.head) = 0;
    if (edge == Edge::Out) {
        if (c.reverse) c.sourceIn -= double(delta) * c.speed;
        c.duration += delta;
    } else {
        if (!c.reverse) c.sourceIn += c.sourceOffset(double(delta));
        c.duration -= delta;
        if (mode == TrimMode::Normal) c.start += delta;
        shiftKeyframes(c, -delta);
    }
}

}  // namespace

Result trim(Project& p, Sequence& s, Id clipId, Edge edge, FrameTime delta, TrimMode mode, bool includeLinked) {
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    Track* t = trackAt(s, loc->track);
    if (t->locked) return Result::fail("Track is locked");
    const Clip& primaryClip = t->clips[loc->index];
    FrameTime edgePos = edge == Edge::In ? primaryClip.start : primaryClip.end();

    // Gather the clips to trim together (linked partners sharing this edge).
    std::vector<Id> group{clipId};
    if (includeLinked && primaryClip.linkGroup) {
        for (Id l : linkedClips(s, clipId)) {
            if (l == clipId) continue;
            const Clip* lc = clipById(s, l);
            FrameTime pos = edge == Edge::In ? lc->start : lc->end();
            if (pos == edgePos) group.push_back(l);
        }
    }
    // The clips of grouped tracks (core/TrackGroups.h) with their edge there, and theirs linked to them.
    if (includeLinked)
        for (Id m : groupEdgeMates(s, clipId, edge))
            for (Id l : linkedClips(s, m)) {
                const Clip* lc = clipById(s, l);
                if (lc && (edge == Edge::In ? lc->start : lc->end()) == edgePos && std::find(group.begin(), group.end(), l) == group.end())
                    group.push_back(l);
            }
    // Clamp the delta across the group.
    for (Id id : group) {
        auto l = locate(s, id);
        Track* lt = trackAt(s, l->track);
        if (lt->locked) continue;
        delta = clampTrim(p, s, *lt, l->index, edge, delta, mode);
    }
    if (delta == 0) {
        Result r;
        r.applied = 0;
        return r;
    }

    std::vector<TrackRef> primary;
    std::map<TrackRef, FrameTime> oldEnd;  // per primary track: where following material starts
    const FrameTime primaryOldEnd = primaryClip.end();
    for (Id id : group) {
        auto l = locate(s, id);
        Track* lt = trackAt(s, l->track);
        if (lt->locked) continue;
        if (std::find(primary.begin(), primary.end(), l->track) == primary.end()) primary.push_back(l->track);
        oldEnd[l->track] = lt->clips[l->index].end();
        applyTrim(lt->clips[l->index], edge, delta, mode);
    }

    if (mode == TrimMode::Ripple) {
        // Out edge: following material shifts by delta. In edge: the clip
        // stays put and following material shifts by -delta. Each track
        // shifts from its own trimmed clip's old end (linked partners may end
        // at different frames); other sync-locked tracks follow the clicked clip.
        FrameTime shift = edge == Edge::Out ? delta : -delta;
        for (TrackRef r : rippleTracks(s, primary)) {
            auto it = oldEnd.find(r);
            bool isPrimary = it != oldEnd.end();
            FrameTime at = isPrimary ? it->second : primaryOldEnd;
            rippleShift(s, {r}, isPrimary ? std::vector<TrackRef>{r} : std::vector<TrackRef>{}, at, shift, group);
        }
    }
    for (TrackRef r : primary) normalize(*trackAt(s, r));
    Result res;
    res.applied = delta;
    return res;
}

Result extendEdit(Project& p, Sequence& s, Id clip, FrameTime target) {
    const auto loc = locate(s, clip);
    if (!loc) return Result::fail("Unknown clip");
    const Track* t = trackAt(s, loc->track);
    if (t->locked) return Result::fail("Track is locked");
    const Clip c = t->clips[loc->index];
    Edge edge = std::llabs(target - c.start) <= std::llabs(target - c.end()) ? Edge::In : Edge::Out;
    if (target < c.start) edge = Edge::In;
    if (target > c.end()) edge = Edge::Out;
    const FrameTime delta = target - (edge == Edge::In ? c.start : c.end());
    if (delta == 0) return Result::fail("");
    if (edge == Edge::In ? target >= c.end() : target <= c.start) return Result::fail("That would leave nothing of the clip");
    // The clip meeting that edge, if any: then the edit rolls.
    const Clip* other = nullptr;
    if (edge == Edge::Out && loc->index + 1 < t->clips.size() && t->clips[loc->index + 1].start == c.end()) other = &t->clips[loc->index + 1];
    if (edge == Edge::In && loc->index > 0 && t->clips[loc->index - 1].end() == c.start) other = &t->clips[loc->index - 1];
    Result r = other ? roll(p, s, edge == Edge::Out ? c.id : other->id, edge == Edge::Out ? other->id : c.id, delta)
                     : trim(p, s, c.id, edge, delta, TrimMode::Normal);
    if (r.ok && r.applied == 0 && delta != 0) return Result::fail("The media ends before there");
    return r;
}

Result roll(Project& p, Sequence& s, Id leftClip, Id rightClip, FrameTime delta) {
    auto la = locate(s, leftClip);
    auto lb = locate(s, rightClip);
    if (!la || !lb || !(la->track == lb->track)) return Result::fail("Roll needs two clips on one track");
    Track* t = trackAt(s, la->track);
    if (t->locked) return Result::fail("Track is locked");
    Clip& a = t->clips[la->index];
    Clip& b = t->clips[lb->index];
    if (a.end() != b.start) return Result::fail("Clips are not adjacent");
    delta = clampTrim(p, s, *t, la->index, Edge::Out, delta, TrimMode::Ripple);
    delta = clampTrim(p, s, *t, lb->index, Edge::In, delta, TrimMode::Ripple);
    applyTrim(a, Edge::Out, delta, TrimMode::Normal);
    applyTrim(b, Edge::In, delta, TrimMode::Normal);
    normalize(*t);
    Result r;
    r.applied = delta;
    return r;
}

Result slip(Project& p, Sequence& s, Id clipId, FrameTime delta) {
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    Track* t = trackAt(s, loc->track);
    if (t->locked) return Result::fail("Track is locked");
    Result res;
    for (Id id : linkedClips(s, clipId)) {
        Clip* c = clipById(s, id);
        FrameTime limit = sourceLimit(p, s, *c);
        const double sp = c->speedAt(0) > 1e-9 ? c->speedAt(0) : 1.0;  // a held frame slips frame by frame
        double shift = double(delta) * sp;
        const double lo = -srcLow(*c), hi = double(limit) - srcHigh(*c);
        if (limit < kInfiniteFrames) shift = lo <= hi ? std::clamp(shift, lo, hi) : 0.0;
        else shift = std::max(shift, lo);
        c->sourceIn += shift;
        if (id == clipId) res.applied = FrameTime(std::llround(shift / sp));
    }
    return res;
}

namespace {
// The clip a linked clip is kept in sync with: the first video clip of its group playing the same media, else the
// first such sound clip (a linked cutaway or a merged clip's other camera is never the reference).
const Clip* syncAnchor(const Sequence& s, const Clip& c) {
    if (!c.linkGroup || !c.mediaId || c.isGenerator()) return nullptr;
    for (const auto* tracks : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *tracks)
            for (const Clip& o : t.clips)
                if (o.linkGroup == c.linkGroup && o.mediaId == c.mediaId && !o.isGenerator()) return &o;
    return nullptr;
}

// How far `c` starts from where `anchor` shows the moment `c` begins with (timeline frames; positive: later).
std::optional<double> offsetFrom(const Clip& anchor, const Clip& c) {
    if (&anchor == &c || c.mediaId != anchor.mediaId || !c.mediaId || c.isGenerator() || anchor.isGenerator()) return std::nullopt;
    // Only clips playing at the same constant speed stay in step all the way along.
    if (c.ramped() || anchor.ramped() || c.reverse != anchor.reverse || std::fabs(c.speed - anchor.speed) > 1e-9) return std::nullopt;
    const double source = c.sourceAt(0);
    return double(c.start) - (double(anchor.start) + anchor.localForSource(source));
}
}  // namespace

std::vector<SyncOffset> syncOffsets(const Sequence& s) {
    std::vector<SyncOffset> out;
    for (TrackRef r : allTracks(s))
        for (const Clip& c : trackAt(s, r)->clips) {
            const Clip* a = syncAnchor(s, c);
            if (!a) continue;
            if (const auto off = offsetFrom(*a, c); off && std::fabs(*off) > 0.5 + 1e-9) out.push_back({c.id, a->id, *off});
        }
    return out;
}

double syncOffset(const Sequence& s, Id clipId) {
    const Clip* c = clipById(s, clipId);
    const Clip* a = c ? syncAnchor(s, *c) : nullptr;
    if (!a) return 0;
    const auto off = offsetFrom(*a, *c);
    return off && std::fabs(*off) > 0.5 + 1e-9 ? *off : 0;
}

Result moveIntoSync(Project& p, Sequence& s, Id clipId) {
    const double off = syncOffset(s, clipId);
    if (off == 0) return Result::fail("That clip is in sync");
    const FrameTime delta = -FrameTime(std::llround(off));
    const Clip* c = clipById(s, clipId);
    if (c->start + delta < 0) return Result::fail("In sync it would start before the sequence does");
    return moveClips(p, s, {clipId}, delta, 0, 0, false);
}

Result slipIntoSync(Project& p, Sequence& s, Id clipId) {
    const double off = syncOffset(s, clipId);
    if (off == 0) return Result::fail("That clip is in sync");
    Clip* c = clipById(s, clipId);
    const Clip* a = syncAnchor(s, *c);
    if (trackAt(s, locate(s, clipId)->track)->locked) return Result::fail("Track is locked");
    // What the picture shows where this clip starts is what it should start with (for a reversed clip its head is the
    // top of its source span, so the span moves by the difference).
    const double want = a->sourceAt(double(c->start - a->start));
    const double in = c->sourceIn + (want - c->sourceAt(0));
    const FrameTime limit = sourceLimit(p, s, *c);
    if (in < -1e-6 || (limit < kInfiniteFrames && in + c->sourceExtent() > double(limit) + 1e-6))
        return Result::fail("There is not enough media to slip it into sync: move it instead");
    c->sourceIn = std::max(0.0, in);
    return {};
}

Result slide(Project& p, Sequence& s, Id clipId, FrameTime delta) {
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    Track* t = trackAt(s, loc->track);
    if (t->locked) return Result::fail("Track is locked");
    size_t i = loc->index;
    Clip& c = t->clips[i];
    bool hasPrev = i > 0 && t->clips[i - 1].end() == c.start;
    bool hasNext = i + 1 < t->clips.size() && t->clips[i + 1].start == c.end();
    if (hasPrev)
        delta = clampTrim(p, s, *t, i - 1, Edge::Out, delta, TrimMode::Ripple);
    else {
        FrameTime prevEnd = i > 0 ? t->clips[i - 1].end() : 0;
        delta = std::max(delta, prevEnd - c.start);
    }
    if (hasNext)
        delta = clampTrim(p, s, *t, i + 1, Edge::In, delta, TrimMode::Ripple);
    else {
        FrameTime nextStart = i + 1 < t->clips.size() ? t->clips[i + 1].start : std::numeric_limits<FrameTime>::max() / 4;
        delta = std::min(delta, nextStart - c.end());
    }
    if (hasPrev) applyTrim(t->clips[i - 1], Edge::Out, delta, TrimMode::Normal);
    if (hasNext) applyTrim(t->clips[i + 1], Edge::In, delta, TrimMode::Normal);
    t->clips[i].start += delta;
    normalize(*t);
    Result r;
    r.applied = delta;
    return r;
}

Result setSpeed(Project& p, Sequence& s, Id clipId, double speed, bool ripple, bool reverse, bool includeLinked) {
    if (!(speed > 0.001) || speed > 100) return Result::fail("Speed out of range");
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    if (trackAt(s, loc->track)->locked) return Result::fail("Track is locked");
    const Clip& primaryClip = trackAt(s, loc->track)->clips[loc->index];
    // Linked partners starting with the clip change speed with it, and the
    // ripple is applied once per track (not once per partner).
    std::vector<Id> group{clipId};
    if (includeLinked && primaryClip.linkGroup)
        for (Id l : linkedClips(s, clipId))
            if (l != clipId)
                if (const Clip* lc = clipById(s, l); lc && lc->start == primaryClip.start) group.push_back(l);
    struct Change {
        TrackRef track;
        Id id;
        FrameTime oldEnd, newDur;
    };
    std::vector<Change> changes;
    for (Id id : group) {
        auto l = locate(s, id);
        Track* t = trackAt(s, l->track);
        if (t->locked) continue;
        const Clip& c = t->clips[l->index];
        FrameTime newDur = std::max<FrameTime>(1, FrameTime(std::llround(c.sourceExtent() / speed)));
        FrameTime limit = sourceLimit(p, s, c);
        if (limit < kInfiniteFrames)
            newDur = std::min<FrameTime>(newDur, std::max<FrameTime>(1, wholeNumber((double(limit) - c.sourceIn) / speed)));
        if (!ripple && l->index + 1 < t->clips.size())
            newDur = std::min<FrameTime>(newDur, t->clips[l->index + 1].start - c.start);
        changes.push_back({l->track, id, c.end(), newDur});
    }
    std::map<TrackRef, FrameTime> growBy, endBy;
    std::vector<TrackRef> primary;
    for (const auto& ch : changes) {
        Clip* c = clipById(s, ch.id);
        growBy[ch.track] = ch.newDur - c->duration;
        endBy[ch.track] = ch.oldEnd;
        primary.push_back(ch.track);
        c->speed = speed;
        c->reverse = reverse;
        c->duration = ch.newDur;
    }
    if (ripple) {
        FrameTime primaryGrow = growBy.count(loc->track) ? growBy[loc->track] : 0;
        for (TrackRef r : rippleTracks(s, primary)) {
            bool isPrimary = growBy.count(r) > 0;
            FrameTime grow = isPrimary ? growBy[r] : primaryGrow;
            FrameTime at = isPrimary ? endBy[r] : (endBy.count(loc->track) ? endBy[loc->track] : 0);
            if (grow != 0)
                rippleShift(s, {r}, isPrimary ? std::vector<TrackRef>{r} : std::vector<TrackRef>{}, at, grow, group);
        }
    }
    for (TrackRef r : primary) normalize(*trackAt(s, r));
    return {};
}

bool setMaintainPitch(Project& p, Sequence& s, Id clipId, bool on) {
    if (!clipById(s, clipId)) return false;
    bool changed = false;
    for (Id id : linkedClips(s, clipId)) {
        Clip* c = clipById(s, id);
        if (!c || c->isGenerator()) continue;
        if (c->timing.empty()) c->timing = makeEffect(p, "time");
        const double v = on ? 1.0 : 0.0;
        if (c->timing.p("maintain_pitch", 0) == v) continue;
        c->timing.params["maintain_pitch"] = Param(v);
        changed = true;
    }
    return changed;
}

Result closeGap(Project& p, Sequence& s, TrackRef r, FrameTime frame) {
    (void)p;
    Track* t = trackAt(s, r);
    if (!editable(t)) return Result::fail("Track is locked");
    FrameTime gapStart = 0;
    FrameTime gapEnd = -1;
    for (const auto& c : t->clips) {
        if (c.start > frame) {
            gapEnd = c.start;
            break;
        }
        gapStart = std::max(gapStart, c.end());
    }
    if (gapEnd < 0 || frame < gapStart || gapEnd <= gapStart) return Result::fail("No gap here");
    FrameTime len = gapEnd - gapStart;
    for (TrackRef tr : rippleTracks(s, {r})) {
        Track* other = trackAt(s, tr);
        if (!editable(other)) continue;
        if (!(tr == r) && !trackEmpty(*other, gapStart, gapEnd)) continue;
        for (auto& c : other->clips)
            if (c.start >= gapEnd) c.start -= len;
        normalize(*other);
    }
    return {};
}

Result insertGap(Project& p, Sequence& s, TrackRef r, FrameTime at, FrameTime length) {
    const Track* t = trackAt(s, r);
    if (!t) return Result::fail("No such track");
    if (!editable(t)) return Result::fail("Track is locked");
    if (length <= 0) return Result::fail("No gap to paste");
    rippleOpen(p, s, std::max<FrameTime>(0, at), length, rippleTracks(s, {r}));
    return {};
}

Result deleteGaps(Project& p, Sequence& s, bool leading, int* closed, FrameTime* frames) {
    (void)p;
    // What is covered on any track, merged.
    std::vector<std::pair<FrameTime, FrameTime>> spans;
    for (TrackRef r : allTracks(s))
        if (const Track* t = trackAt(s, r))
            for (const Clip& c : t->clips) spans.push_back({c.start, c.end()});
    std::sort(spans.begin(), spans.end());
    std::vector<std::pair<FrameTime, FrameTime>> covered;
    for (const auto& sp : spans) {
        if (!covered.empty() && sp.first <= covered.back().second) covered.back().second = std::max(covered.back().second, sp.second);
        else covered.push_back(sp);
    }
    // The gaps between them (and before the first, when asked), last first so earlier ones keep their place.
    std::vector<std::pair<FrameTime, FrameTime>> gaps;
    if (leading && !covered.empty() && covered.front().first > 0) gaps.push_back({0, covered.front().first});
    for (size_t i = 1; i < covered.size(); ++i) gaps.push_back({covered[i - 1].second, covered[i].first});
    std::reverse(gaps.begin(), gaps.end());
    auto lockedAfter = [&](FrameTime at) {
        for (TrackRef r : allTracks(s))
            if (const Track* t = trackAt(s, r); t && t->locked)
                for (const Clip& c : t->clips)
                    if (c.start >= at) return true;
        return false;
    };
    auto shiftParam = [](Param& q, FrameTime from, FrameTime len) {
        // Keys in the gap go; those after it move up. What they left at the gap's end is keyed there first, so a
        // switch or mute turned on in the gap still holds after it.
        const auto inGap = [&](const Keyframe& k) { return k.t > from - len && k.t < from; };
        auto lastInGap = std::find_if(q.keys.rbegin(), q.keys.rend(), inGap);
        const bool keyedAtEnd = std::any_of(q.keys.begin(), q.keys.end(), [&](const Keyframe& k) { return k.t == from; });
        if (lastInGap != q.keys.rend() && !keyedAtEnd) {
            Keyframe k = *lastInGap;
            k.t = from;
            k.v = q.at(from);
            q.keys.insert(std::lower_bound(q.keys.begin(), q.keys.end(), from, [](const Keyframe& x, FrameTime t) { return x.t < t; }), k);
        }
        std::erase_if(q.keys, inGap);
        for (Keyframe& k : q.keys)
            if (k.t >= from) k.t -= len;
    };
    int count = 0;
    FrameTime total = 0;
    for (const auto& [a, b] : gaps) {
        const FrameTime len = b - a;
        if (len <= 0 || lockedAfter(b)) continue;
        for (TrackRef r : allTracks(s)) {
            Track* t = trackAt(s, r);
            if (!t) continue;
            for (Clip& c : t->clips)
                if (c.start >= b) c.start -= len;
            shiftParam(t->volumeAuto, b, len);
            shiftParam(t->panAuto, b, len);
            shiftParam(t->muteAuto, b, len);
            shiftParam(t->volumeTrim, b, len);
            for (Param* lane : {&t->surroundXAuto, &t->surroundYAuto, &t->surroundZAuto}) shiftParam(*lane, b, len);
            for (Send& sd : t->sends) shiftParam(sd.levelAuto, b, len), shiftParam(sd.levelTrim, b, len);
            for (Effect& e : t->effects)
                for (auto& [name, q] : e.params) shiftParam(q, b, len);
        }
        // Buses and the master are keyed in timeline frames too.
        for (Bus& bus : s.buses) {
            for (Param* lane : {&bus.volumeAuto, &bus.panAuto, &bus.muteAuto, &bus.volumeTrim}) shiftParam(*lane, b, len);
            for (Effect& e : bus.effects)
                for (auto& [name, q] : e.params) shiftParam(q, b, len);
        }
        for (Effect& e : s.masterEffects)
            for (auto& [name, q] : e.params) shiftParam(q, b, len);
        for (CaptionTrack& ct : s.captionTracks) {
            for (Caption& c : ct.captions)
                if (c.start >= b) {
                    c.start -= len;
                    c.end -= len;
                } else if (c.end > a) {  // reaching into the gap: ends where it starts
                    c.end = std::max(c.start + 1, std::min(c.end, a));
                }
        }
        for (Marker& m : s.markers) {
            if (m.t >= b) m.t -= len;
            else if (m.t > a) m.t = a;
            // Its review drawing with the frame it was drawn on.
            if (m.drawnAt >= b) m.drawnAt -= len;
            else if (m.drawnAt > a) m.drawnAt = a;
        }
        rippleAdrCues(s, a, b);
        if (s.inPoint >= b) s.inPoint -= len;
        if (s.outPoint >= b) s.outPoint -= len;
        ++count;
        total += len;
    }
    if (closed) *closed = count;
    if (frames) *frames = total;
    if (count == 0) return Result::fail(gaps.empty() ? "There are no gaps" : "The gaps are held by locked tracks");
    return {};
}

std::vector<Id> soloedTracks(const Sequence& s) {
    std::vector<Id> out;
    for (TrackRef r : allTracks(s))
        if (const Track* t = trackAt(s, r); t && t->solo) out.push_back(t->id);
    return out;
}

Result setSoloedTracks(Sequence& s, const std::vector<Id>& tracks) {
    bool changed = false;
    for (TrackRef r : allTracks(s)) {
        Track* t = trackAt(s, r);
        const bool on = std::find(tracks.begin(), tracks.end(), t->id) != tracks.end();
        if (t->solo != on) t->solo = on, changed = true;
    }
    if (!changed) return Result::fail(tracks.empty() ? "No track is soloed" : "Those tracks are soloed already");
    return {};
}

Result liftRange(Project& p, Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& tracks) {
    if (b <= a) return Result::fail("Set In and Out points first");
    for (TrackRef r : tracks) {
        Track* t = trackAt(s, r);
        if (editable(t)) clearRange(p, *t, a, b);
    }
    return {};
}

Result extractRange(Project& p, Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& tracks) {
    if (b <= a) return Result::fail("Set In and Out points first");
    for (TrackRef r : tracks) {
        Track* t = trackAt(s, r);
        if (!editable(t)) continue;
        clearRange(p, *t, a, b);
        for (auto& c : t->clips)
            if (c.start >= b) c.start -= (b - a);
        normalize(*t);
    }
    return {};
}

Result linkClips(Project& p, Sequence& s, const std::vector<Id>& ids) {
    if (ids.size() < 2) return Result::fail("Select at least two clips");
    Id group = p.newId();
    for (Id id : ids)
        if (Clip* c = clipById(s, id)) c->linkGroup = group;
    return {};
}

Result unlinkClips(Sequence& s, const std::vector<Id>& ids) {
    for (Id id : expandLinks(s, ids))
        if (Clip* c = clipById(s, id)) c->linkGroup = 0;
    return {};
}

std::vector<ClipboardItem> copyClips(const Sequence& s, const std::vector<Id>& ids) {
    std::vector<ClipboardItem> items;
    FrameTime minStart = std::numeric_limits<FrameTime>::max();
    for (Id id : ids) {
        auto loc = locate(s, id);
        if (!loc) continue;
        const Clip& c = trackAt(s, loc->track)->clips[loc->index];
        items.push_back({loc->track, c, sharedNodesUsed(s, c)});
        minStart = std::min(minStart, c.start);
    }
    for (auto& it : items) it.clip.start -= minStart;
    return items;
}

namespace {

// Every effect in a clip.
void forEachEffect(Clip& c, const std::function<void(Effect&)>& fn) {
    for (Effect* e : {&c.motion, &c.audio, &c.generator, &c.timing}) fn(*e);
    for (Effect& e : c.effects) fn(e);
    for (GradeVersion& v : c.gradeVersions)  // (the grades put aside: they come into the stack as they are)
        for (Effect& e : v.effects) fn(e);
    for (auto& [target, trim] : c.trims) fn(trim);
    for (CompositeNode& n : c.composite.nodes) {
        fn(n.generator);
        for (Effect& e : n.effects) fn(e);
    }
}

// Does `fn` to the original that a rendered clip keeps (Restore brings it back), when it has one.
void changeOriginal(Clip& c, const std::function<void(Clip&)>& fn) {
    Clip was;
    if (c.unrendered.empty() || !clipFromJsonString(c.unrendered, was)) return;
    fn(was);
    c.unrendered = clipToJsonString(was);
}

}  // namespace

void freshClipIds(Project& p, Clip& c, std::map<Id, Id>* made) {
    forEachEffect(c, [&](Effect& e) {
        if (!e.id && e.empty()) return;
        const Id fresh = p.newId();
        if (made && e.id) made->try_emplace(e.id, fresh);
        e.id = fresh;
    });
    for (CompositeNode& n : c.composite.nodes) n.id = p.newId();
    changeOriginal(c, [&](Clip& was) { freshClipIds(p, was, made); });
}

Result pasteClips(Project& p, Sequence& s, const std::vector<ClipboardItem>& items, FrameTime at, bool insertMode) {
    if (items.empty()) return Result::fail("Clipboard is empty");
    std::map<Id, Id> groups;
    FrameTime len = 0;
    std::vector<TrackRef> targets;
    for (const auto& it : items) {
        len = std::max(len, it.clip.end());
        if (!trackAt(s, it.track)) return Result::fail("Target track missing");
        if (std::find(targets.begin(), targets.end(), it.track) == targets.end()) targets.push_back(it.track);
    }
    if (insertMode) rippleOpen(p, s, at, len, rippleTracks(s, targets));
    Result res;
    for (const auto& it : items) {
        Clip c = it.clip;
        c.id = p.newId();
        c.start += at;
        if (c.linkGroup) {
            auto g = groups.find(c.linkGroup);
            if (g == groups.end()) g = groups.emplace(c.linkGroup, p.newId()).first;
            c.linkGroup = g->second;
        }
        freshClipIds(p, c);
        remapSharedNodes(c, adoptSharedNodes(p, s, it.sharedNodes));
        Result r = overwrite(p, s, it.track, c);
        res.created.insert(res.created.end(), r.created.begin(), r.created.end());
    }
    return res;
}

// ---------------------------------------------------------------------------
// Editing from a sequence

namespace {

// The transitions of `s` whose clips are all among `ids` (a fade's one side, a dissolve's two).
void keepTransitions(const Sequence& s, const std::set<Id>& ids, SequenceRange& r) {
    for (TrackRef t : allTracks(s))
        if (const Track* tk = trackAt(const_cast<Sequence&>(s), t))
            for (const Transition& tr : tk->transitions) {
                if (!tr.clipA && !tr.clipB) continue;
                if ((tr.clipA && !ids.count(tr.clipA)) || (tr.clipB && !ids.count(tr.clipB))) continue;
                r.transitions.push_back({t, tr});
            }
}

}  // namespace

SequenceRange copySequenceRange(const Sequence& src, FrameTime in, FrameTime out) {
    SequenceRange r;
    if (out < 0 || out > src.duration()) out = src.duration();  // (an Out on the end frame itself)
    in = std::max<FrameTime>(0, in);
    if (out <= in) return r;
    // Cut on a copy at both ends, the new pieces' ids above every id in it (all get new ones when placed). Each piece
    // keeps its clip's link group: the pieces outside are dropped, so a J- or L-cut stays linked.
    Project scratch;
    Sequence s = src;
    for (TrackRef t : allTracks(s))
        for (const Clip& c : trackAt(s, t)->clips) scratch.nextId = std::max({scratch.nextId, c.id + 1, c.linkGroup + 1});
    for (FrameTime at : {in, out})
        for (TrackRef t : allTracks(s)) {
            Track& track = *trackAt(s, t);
            for (size_t i = 0; i < track.clips.size(); ++i)
                if (track.clips[i].start < at && track.clips[i].end() > at) {
                    splitClip(scratch, track, i, at);
                    break;
                }
            normalize(track);
        }
    std::set<Id> ids;
    for (TrackRef t : allTracks(s))
        for (const Clip& c : trackAt(s, t)->clips)
            if (c.start >= in && c.end() <= out) {
                Clip copy = c;
                copy.start -= in;
                r.clips.push_back({t, copy, sharedNodesUsed(s, c)});
                ids.insert(c.id);
            }
    keepTransitions(s, ids, r);
    r.length = out - in;
    return r;
}

SequenceRange copySequenceClips(const Sequence& s, const std::vector<Id>& chosen) {
    SequenceRange r;
    r.clips = copyClips(s, expandLinks(s, chosen));
    std::set<Id> ids;
    for (const ClipboardItem& it : r.clips) {
        ids.insert(it.clip.id);
        r.length = std::max(r.length, it.clip.end());
    }
    keepTransitions(s, ids, r);
    return r;
}

Result pasteRange(Project& p, Sequence& s, const SequenceRange& r, FrameTime at, int video, int audio, bool insert) {
    if (r.clips.empty()) return Result::fail("Nothing to place");
    int lowV = std::numeric_limits<int>::max(), lowA = std::numeric_limits<int>::max();
    for (const ClipboardItem& it : r.clips) {
        int& low = it.track.kind == TrackKind::Video ? lowV : lowA;
        low = std::min(low, it.track.index);
    }
    auto mapped = [&](TrackRef t) {
        return TrackRef{t.kind, std::max(0, t.kind == TrackKind::Video ? video + t.index - lowV : audio + t.index - lowA)};
    };
    std::vector<TrackRef> targets;
    for (const ClipboardItem& it : r.clips) {
        const TrackRef t = mapped(it.track);
        auto& tracks = t.kind == TrackKind::Video ? s.videoTracks : s.audioTracks;
        while (int(tracks.size()) <= t.index) addTrack(p, s, t.kind);
        if (!editable(trackAt(s, t))) return Result::fail("A target track is locked");
        if (std::find(targets.begin(), targets.end(), t) == targets.end()) targets.push_back(t);
    }
    at = std::max<FrameTime>(0, at);
    if (insert) rippleOpen(p, s, at, std::max<FrameTime>(1, r.length), rippleTracks(s, targets));
    Result res;
    std::map<Id, Id> ids, groups;
    for (const ClipboardItem& it : r.clips) {
        Clip c = it.clip;
        const Id old = c.id;
        c.id = p.newId();
        ids[old] = c.id;
        c.start += at;
        if (c.linkGroup) {
            auto g = groups.find(c.linkGroup);
            if (g == groups.end()) g = groups.emplace(c.linkGroup, p.newId()).first;
            c.linkGroup = g->second;
        }
        freshClipIds(p, c);
        remapSharedNodes(c, adoptSharedNodes(p, s, it.sharedNodes));
        const Result placed = overwrite(p, s, mapped(it.track), c);
        if (placed.ok) res.created.push_back(c.id);
    }
    for (const auto& [track, tr] : r.transitions) {
        Transition t = tr;
        t.id = p.newId();
        t.params.id = p.newId();
        t.clipA = tr.clipA ? ids[tr.clipA] : 0;
        t.clipB = tr.clipB ? ids[tr.clipB] : 0;
        if (Track* tk = trackAt(s, mapped(track))) tk->transitions.push_back(t);
    }
    if (res.created.empty()) return Result::fail("Nothing could be placed");
    return res;
}

bool sequenceUses(const Project& p, Id seq, Id target) {
    std::set<Id> seen;
    std::function<bool(Id)> uses = [&](Id id) {
        if (id == target) return true;
        if (!seen.insert(id).second) return false;
        const Sequence* s = p.findSequence(id);
        if (!s) return false;
        for (TrackRef t : allTracks(*s))
            for (const Clip& c : trackAt(const_cast<Sequence&>(*s), t)->clips)
                if (const MediaItem* m = p.findMedia(c.mediaId); m && m->kind == MediaKind::Sequence && uses(m->sequenceId)) return true;
        return false;
    };
    return uses(seq);
}

Result placeSequenceClips(Project& p, Sequence& s, Id source, FrameTime in, FrameTime out, FrameTime at, int video, int audio,
                          bool insert, bool useVideo, bool useAudio) {
    const Sequence* src = p.findSequence(source);
    if (!src) return Result::fail("Unknown sequence");
    if (sequenceUses(p, source, s.id)) return Result::fail("A sequence cannot be placed inside itself");
    if (!(src->fps == s.fps)) return Result::fail("That sequence runs at another frame rate; place it as a nested clip");
    SequenceRange r = copySequenceRange(*src, in, out);
    if (!useVideo || !useAudio) {
        auto left = [&](const TrackRef& t) { return t.kind == TrackKind::Video ? !useVideo : !useAudio; };
        r.clips.erase(std::remove_if(r.clips.begin(), r.clips.end(), [&](const ClipboardItem& it) { return left(it.track); }), r.clips.end());
        r.transitions.erase(std::remove_if(r.transitions.begin(), r.transitions.end(), [&](const auto& t) { return left(t.first); }),
                            r.transitions.end());
    }
    if (r.clips.empty()) return Result::fail("No clips there");
    return pasteRange(p, s, r, at, video, audio, insert);
}

Result duplicateClips(Project& p, Sequence& s, const std::vector<Id>& ids, FrameTime at) {
    return pasteClips(p, s, copyClips(s, expandLinks(s, ids)), at, false);
}

// ---------------------------------------------------------------------------
// Transitions

namespace {

Result addTransitionHere(Project& p, Sequence& s, Id clipId, Edge edge, const std::string& type, FrameTime duration);

// The transitions on the grouped tracks (core/TrackGroups.h, editing switch) of the one with id `id` that join clips
// at the same frame in the same way (a dissolve, a fade in or a fade out).
std::vector<Id> transitionMates(const Sequence& s, Id id) {
    std::vector<Id> out;
    TrackRef where;
    const Transition* tr = transitionById(const_cast<Sequence&>(s), id, &where);
    if (!tr) return out;
    const Track* t = trackAt(s, where);
    FrameTime from = 0, to = 0;
    if (!transitionRange(*t, *tr, from, to)) return out;
    const std::vector<TrackRef> tracks = groupTracks(s, where, GroupSwitch::Editing);
    for (size_t k = 1; k < tracks.size(); ++k) {
        if (tracks[k].kind != where.kind) continue;
        const Track* o = trackAt(s, tracks[k]);
        for (const Transition& m : o->transitions) {
            FrameTime a = 0, b = 0;
            if ((m.clipA != 0) == (tr->clipA != 0) && (m.clipB != 0) == (tr->clipB != 0) && transitionRange(*o, m, a, b) &&
                (tr->clipA ? (tr->clipB ? a + m.duration / 2 == from + tr->duration / 2 : b == to) : a == from))
                out.push_back(m.id);
        }
    }
    return out;
}

}  // namespace

Result addTransition(Project& p, Sequence& s, Id clipId, Edge edge, const std::string& type, FrameTime duration) {
    // The clips of grouped tracks of the same kind (a picture transition is not a sound's) with their edge there get
    // one too.
    std::vector<Id> mates = groupEdgeMates(s, clipId, edge);
    const auto here = locate(s, clipId);
    std::erase_if(mates, [&](Id m) {
        const auto at = locate(s, m);
        return !here || !at || at->track.kind != here->track.kind;
    });
    Result r = addTransitionHere(p, s, clipId, edge, type, duration);
    if (r.ok)
        for (Id m : mates) {
            Result o = addTransitionHere(p, s, m, edge, type, duration);
            if (o.ok) r.created.insert(r.created.end(), o.created.begin(), o.created.end());
        }
    return r;
}

namespace {

Result addTransitionHere(Project& p, Sequence& s, Id clipId, Edge edge, const std::string& type, FrameTime duration) {
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    Track* t = trackAt(s, loc->track);
    if (t->locked) return Result::fail("Track is locked");
    const Clip& c = t->clips[loc->index];
    Transition tr;
    tr.id = p.newId();
    tr.duration = std::max<FrameTime>(2, duration);
    std::string ty = type;
    const EffectInfo* info = findEffectInfo(ty);
    bool audio = loc->track.kind == TrackKind::Audio;
    if (!audio && ofx::isOfxType(ty)) {
        // An OpenFX transition plug-in (render/Ofx.h): type "ofx", its plug-in and settings in its parameters.
        ofx::PluginDesc d;
        if (!ofx::Registry::instance().find(ty.substr(std::char_traits<char>::length(ofx::kTypePrefix)), d) || !d.transition())
            return Result::fail("That OpenFX plug-in is not an installed transition");
        tr.type = "ofx";
        tr.params = ofx::makeEffect(p, d);
    } else {
        if (audio && (!info || info->category != EffectCategory::AudioTransition)) ty = "crossfade";
        if (!audio && (!info || info->category != EffectCategory::VideoTransition)) ty = "cross_dissolve";
        tr.type = ty;
        tr.params = makeEffect(ty, p.newId());
    }
    if (edge == Edge::Out) {
        tr.clipA = c.id;
        if (loc->index + 1 < t->clips.size() && t->clips[loc->index + 1].start == c.end())
            tr.clipB = t->clips[loc->index + 1].id;
    } else {
        tr.clipB = c.id;
        if (loc->index > 0 && t->clips[loc->index - 1].end() == c.start) tr.clipA = t->clips[loc->index - 1].id;
    }
    // Replace an existing transition at the same edit point.
    t->transitions.erase(std::remove_if(t->transitions.begin(), t->transitions.end(),
                                        [&](const Transition& o) { return o.clipA == tr.clipA && o.clipB == tr.clipB; }),
                         t->transitions.end());
    Id id = tr.id;
    t->transitions.push_back(std::move(tr));
    normalize(*t);
    Result r;
    r.created.push_back(id);
    return r;
}

}  // namespace

Result addTransitionsToClips(Project& p, Sequence& s, const std::vector<Id>& clips, const std::string& videoType,
                             const std::string& audioType, FrameTime duration) {
    Result res;
    std::string why = "Select clips on unlocked tracks";
    std::set<std::pair<Id, Id>> done;  // edit points given one: (clip before, clip after), 0 for a gap
    for (Id id : clips) {
        for (Edge edge : {Edge::In, Edge::Out}) {
            const auto loc = locate(s, id);
            if (!loc) break;
            const Track* t = trackAt(s, loc->track);
            if (t->locked) {
                why = "The clips' tracks are locked";
                break;
            }
            const Clip& c = t->clips[loc->index];
            std::pair<Id, Id> point{0, 0};
            if (edge == Edge::Out) {
                point.first = c.id;
                if (loc->index + 1 < t->clips.size() && t->clips[loc->index + 1].start == c.end()) point.second = t->clips[loc->index + 1].id;
            } else {
                point.second = c.id;
                if (loc->index > 0 && t->clips[loc->index - 1].end() == c.start) point.first = t->clips[loc->index - 1].id;
            }
            if (!done.insert(point).second) continue;
            const bool audio = loc->track.kind == TrackKind::Audio;
            // (A grouped track's clips are among `clips` when they are meant to get one: a selection holds them.)
            const Result r = addTransitionHere(p, s, id, edge, audio ? audioType : videoType, duration);
            if (r.ok) res.created.insert(res.created.end(), r.created.begin(), r.created.end());
            else why = r.error;
        }
    }
    return res.created.empty() ? Result::fail(why) : res;
}

FrameTime previousClipEdge(const Sequence& s, FrameTime frame) {
    FrameTime best = -1;
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips)
                for (FrameTime e : {c.start, c.end()})
                    if (e < frame) best = std::max(best, e);
    return best;
}

FrameTime nextClipEdge(const Sequence& s, FrameTime frame) {
    FrameTime best = -1;
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips)
                for (FrameTime e : {c.start, c.end()})
                    if (e > frame && (best < 0 || e < best)) best = e;
    return best;
}

Result rippleTrimToPlayhead(Project& p, Sequence& s, FrameTime frame, bool previous) {
    const FrameTime edit = previous ? previousClipEdge(s, frame) : nextClipEdge(s, frame);
    if (edit < 0) return Result::fail(previous ? "No edit before the playhead" : "No edit after the playhead");
    const FrameTime a = previous ? edit : frame, b = previous ? frame : edit;
    std::vector<TrackRef> tracks;
    for (TrackRef r : allTracks(s))
        if (editable(trackAt(s, r))) tracks.push_back(r);
    Result r = extractRange(p, s, a, b, tracks);
    if (r.ok) r.applied = b - a;
    return r;
}

namespace {

// Transform parameters that belong to Motion (not Opacity) in Paste Attributes.
bool isOpacityParam(const std::string& name) { return name == "opacity"; }

void copyEffectsOnto(Project& p, const std::vector<Effect>& from, std::vector<Effect>& to) {
    for (Effect e : from) {
        e.id = p.newId();
        to.push_back(std::move(e));
    }
}

}  // namespace

Result pasteAttributes(Project& p, Sequence& s, const Clip& from, TrackKind fromKind, const std::vector<Id>& to,
                       unsigned what, const std::vector<SharedNode>& sharedNodes) {
    Result res;
    for (Id id : to) {
        auto loc = locate(s, id);
        if (!loc || id == from.id) continue;
        Track* t = trackAt(s, loc->track);
        if (!editable(t)) continue;
        Clip& c = t->clips[loc->index];
        const bool video = loc->track.kind == TrackKind::Video;
        bool changed = false;
        if (video && (what & AttrMotion)) {
            const Id keep = c.motion.id;
            for (const auto& [name, prm] : from.motion.params)
                if (!isOpacityParam(name)) c.motion.params[name] = prm;
            c.motion.id = keep;
            c.animIn = from.animIn;  // animation presets go with the motion
            c.animOut = from.animOut;
            c.animLoop = from.animLoop;
            changed = true;
        }
        if (video && (what & AttrOpacity)) {
            auto it = from.motion.params.find("opacity");
            if (it != from.motion.params.end()) c.motion.params["opacity"] = it->second;
            else c.motion.params.erase("opacity");
            c.blendMode = from.blendMode;
            changed = true;
        }
        if (what & AttrTimeRemap) {
            const Id keep = c.timing.id ? c.timing.id : p.newId();
            c.timing = from.timing;
            c.timing.id = keep;
            changed = true;
        }
        if (!video && (what & AttrVolume)) {
            const Id keep = c.audio.id;
            c.audio.params = from.audio.params;
            c.audio.id = keep;
            changed = true;
        }
        if ((what & AttrEffects) && loc->track.kind == fromKind) {
            // (those in its node graph are its grade)
            std::vector<Effect> outside;
            for (const Effect& e : from.effects)
                if (!e.node || from.grade.empty()) {
                    outside.push_back(e);
                    outside.back().node = 0;
                }
            copyEffectsOnto(p, outside, c.effects);
            changed = changed || !outside.empty();
        }
        if (video && (what & AttrGrade) && fromKind == TrackKind::Video && !from.grade.empty()) {
            // The graph and its nodes' effects in place of the clip's, where its own graph ran (or after its effects).
            const std::map<Id, Id> sharedIds = adoptSharedNodes(p, s, sharedNodes);
            std::vector<Effect> nodes;
            for (const Effect& e : from.effects)
                if (e.node) nodes.push_back(e);
            const auto first = std::find_if(c.effects.begin(), c.effects.end(), [](const Effect& e) { return e.node != 0; });
            const size_t at = size_t(std::count_if(c.effects.begin(), first, [](const Effect& e) { return e.node == 0; }));
            std::erase_if(c.effects, [](const Effect& e) { return e.node != 0; });
            std::vector<Effect> copied;
            copyEffectsOnto(p, nodes, copied);
            c.effects.insert(c.effects.begin() + std::ptrdiff_t(at), copied.begin(), copied.end());
            c.grade = from.grade;
            remapSharedNodes(c.grade, sharedIds);
            forEachGradeNode(c.grade, [&](GradeNode& n) {
                if (n.shared && !findSharedNode(s, n.shared)) n.shared = 0;  // (a shared node not to be had: empty)
            });
            changed = true;
        }
        if (video && (what & AttrTrims) && fromKind == TrackKind::Video && !from.trims.empty()) {
            // (keyed to the source's start: they play the same way on a clip as long)
            c.trims = from.trims;
            for (auto& [target, trim] : c.trims)
                if (trim.id) trim.id = p.newId();
            changed = true;
        }
        if (changed) res.created.push_back(id);
    }
    if (res.created.empty()) return Result::fail("Nothing to paste onto");
    res.applied = FrameTime(res.created.size());
    res.created.clear();
    return res;
}

Result removeAttributes(Project& p, Sequence& s, const std::vector<Id>& ids, unsigned what) {
    Result res;
    for (Id id : ids) {
        auto loc = locate(s, id);
        if (!loc) continue;
        Track* t = trackAt(s, loc->track);
        if (!editable(t)) continue;
        Clip& c = t->clips[loc->index];
        const bool video = loc->track.kind == TrackKind::Video;
        if (video && (what & AttrMotion)) {
            const Effect fresh = makeEffect("transform", c.motion.id);
            for (auto it = c.motion.params.begin(); it != c.motion.params.end();)
                if (isOpacityParam(it->first)) ++it;
                else it = c.motion.params.erase(it);
            for (const auto& [name, prm] : fresh.params)
                if (!isOpacityParam(name)) c.motion.params[name] = prm;
            c.animIn = c.animOut = c.animLoop = {};
        }
        if (video && (what & AttrOpacity)) {
            const Effect fresh = makeEffect("transform", 0);
            auto it = fresh.params.find("opacity");
            if (it != fresh.params.end()) c.motion.params["opacity"] = it->second;
            else c.motion.params.erase("opacity");
            c.blendMode = "normal";
        }
        if (what & AttrTimeRemap) c.timing = makeEffect("time", c.timing.id ? c.timing.id : p.newId());
        if (!video && (what & AttrVolume)) c.audio = makeEffect("volume", c.audio.id);
        if (what & AttrGrade) {
            std::erase_if(c.effects, [](const Effect& e) { return e.node != 0; });
            c.grade = {};
        }
        if (what & AttrEffects) std::erase_if(c.effects, [&](const Effect& e) { return e.node == 0 || c.grade.empty(); });
        if (video && (what & AttrTrims)) c.trims.clear();
        ++res.applied;
    }
    if (res.applied == 0) return Result::fail("No clips to change");
    return res;
}

Result addFrameHold(Project& p, Sequence& s, Id clipId, FrameTime frame) {
    auto loc = locate(s, clipId);
    if (!loc || loc->track.kind != TrackKind::Video) return Result::fail("Frame Hold needs a video clip");
    Track* t = trackAt(s, loc->track);
    if (!editable(t)) return Result::fail("Track is locked");
    const Clip& c = t->clips[loc->index];
    if (!c.contains(frame)) return Result::fail("The playhead is not over the clip");
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m || m->kind != MediaKind::Video) return Result::fail("Frame Hold needs a video clip");
    Id held = clipId;
    if (frame > c.start) {
        held = splitClip(p, *t, loc->index, frame);
        normalize(*t);
    }
    Clip* h = clipById(s, held);
    if (!h) return Result::fail("Could not split the clip");
    // The frame on screen at the split, held: Time Remapping at 0 % from there.
    if (h->timing.empty()) h->timing = makeEffect("time", p.newId());
    h->reverse = false;
    h->timing.params["speed"] = Param(0.0);
    Result r;
    r.created.push_back(held);
    return r;
}

const std::vector<SpeedRampPreset>& speedRampPresets() {
    static const std::vector<SpeedRampPreset> presets = {
        {"montage", "Montage", "Quick, slow, quick, slow, quick: a rhythmic run of moments", {{0, 1.6}, {0.3, 0.4}, {0.55, 2.2}, {0.8, 0.4}, {1, 1.6}}},
        {"hero", "Hero", "Speeds up, lingers on the moment in the middle, speeds away", {{0, 1}, {0.3, 2.5}, {0.5, 0.2}, {0.7, 2.5}, {1, 1}}},
        {"bullet", "Bullet", "Fast in, almost stopped through the middle, fast out", {{0, 2.5}, {0.4, 0.12}, {0.6, 0.12}, {1, 2.5}}},
        {"jump_cut", "Jump Cut", "A sudden burst of speed in the middle", {{0, 1}, {0.4, 1}, {0.5, 5}, {0.6, 1}, {1, 1}}},
        {"flash_in", "Flash In", "Rushes in, then plays at an even pace", {{0, 5}, {0.35, 1}, {1, 1}}},
        {"flash_out", "Flash Out", "Plays at an even pace, then rushes away", {{0, 1}, {0.65, 1}, {1, 5}}},
        {"slow_in", "Ease into Slow Motion", "Slows gradually to a third of the pace", {{0, 1.6}, {1, 0.35}}},
        {"fast_out", "Ease out of Slow Motion", "Starts in slow motion and gathers pace", {{0, 0.35}, {1, 1.6}}},
    };
    return presets;
}

Result applySpeedRamp(Project& p, Sequence& s, Id clipId, const std::string& preset) {
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    if (!editable(trackAt(s, loc->track))) return Result::fail("Track is locked");
    const Clip base = trackAt(s, loc->track)->clips[loc->index];
    if (base.isGenerator()) return Result::fail("Speed ramps need footage");
    if (base.reverse) return Result::fail("Speed ramps need a clip that plays forwards");
    Param curve(100.0);
    if (preset != "none") {
        const auto& all = speedRampPresets();
        auto it = std::find_if(all.begin(), all.end(), [&](const SpeedRampPreset& r) { return r.id == preset; });
        if (it == all.end()) return Result::fail("Unknown speed ramp \"" + preset + "\"");
        if (base.duration < 8) return Result::fail("The clip is too short to ramp");
        for (const auto& [u, v] : it->shape)
            curve.addKey(FrameTime(std::llround(u * double(base.duration - 1))), v * 100, Interp::Smooth);
        // The same footage in the same length: the curve scaled to play what the clip played before.
        Clip trial = base;
        if (trial.timing.empty()) trial.timing = makeEffect("time", 0);
        trial.timing.params["speed"] = curve;
        const double before = base.sourceExtent(), after = trial.sourceExtent();
        if (after <= 0 || before <= 0) return Result::fail("The clip has no footage to ramp");
        for (Keyframe& k : curve.keys) k.v *= before / after;
    }
    bool any = false;
    for (Id id : linkedClips(s, clipId)) {
        auto l = locate(s, id);
        if (!l || !editable(trackAt(s, l->track))) continue;
        Clip& c = trackAt(s, l->track)->clips[l->index];
        if (c.start != base.start || c.duration != base.duration || c.reverse) continue;
        if (c.timing.empty()) c.timing = makeEffect("time", p.newId());
        c.timing.params["speed"] = curve;
        any = true;
    }
    return any ? Result{} : Result::fail("Nothing to ramp");
}

Result replaceClip(Project& p, Sequence& s, Id clipId, Id mediaId, double srcAlign, FrameTime at) {
    const MediaItem* m = p.findMedia(mediaId);
    if (!m) return Result::fail("Unknown media");
    auto loc = locate(s, clipId);
    if (!loc) return Result::fail("Unknown clip");
    const Clip& base = trackAt(s, loc->track)->clips[loc->index];
    // The new in-point: srcAlign at `at` (at the clip's speed).
    const double sourceIn = srcAlign - double(at - base.start) * base.speed;
    if (sourceIn < -1e-6) return Result::fail("The source does not reach back to the clip's start");
    Result res;
    for (Id id : linkedClips(s, clipId)) {
        auto l = locate(s, id);
        if (!l) continue;
        Track* t = trackAt(s, l->track);
        if (!editable(t)) continue;
        Clip& c = t->clips[l->index];
        const bool video = l->track.kind == TrackKind::Video;
        if (video ? !(m->hasVideo || m->kind == MediaKind::Image) : !m->hasAudio) continue;
        Clip fresh = makeClip(p, *m, l->track.kind, s);
        if (c.mediaId != mediaId) c.channels = fresh.channels;  // another file's channels
        c.mediaId = mediaId;
        c.name = fresh.name;
        c.sourceIn = std::max(0.0, sourceIn);
        c.reverse = false;
        c.unrendered.clear();
        const FrameTime limit = sourceLimit(p, s, c);
        if (limit < kInfiniteFrames && srcHigh(c) > double(limit) + 1e-6)
            return Result::fail("The source is too short for the clip");
        res.created.push_back(id);
    }
    if (res.created.empty()) return Result::fail("The source has nothing for this clip's tracks");
    return res;
}

Result replaceSources(Project& p, Sequence& s, const std::vector<Id>& ids, Id mediaId, bool byTimecode) {
    const MediaItem* m = p.findMedia(mediaId);
    if (!m) return Result::fail("Unknown media");
    if (ids.empty()) return Result::fail("Select the clips to repoint");
    if (m->kind == MediaKind::Sequence && sequenceUses(p, m->sequenceId, s.id)) return Result::fail("A sequence cannot be placed inside itself");
    if (byTimecode && m->timecode < 0) return Result::fail("\"" + m->name + "\" has no timecode");
    const double fps = s.fpsValue();
    Sequence work = s;  // (the sequence changes only when every clip can be repointed)
    Result res;
    std::set<Id> done;
    for (Id id : ids) {
        if (done.count(id)) continue;
        const Clip* picked = clipById(work, id);
        if (!picked) return Result::fail("Unknown clip");
        const Id from = picked->mediaId;
        // The clip and those linked to it that play the same media (not a separate recorder's sound), each from its
        // own source time (an L-cut's sound keeps its lead).
        for (Id l : linkedClips(work, id)) {
            if (!done.insert(l).second) continue;
            const auto loc = locate(work, l);
            if (!loc) continue;
            Track* t = trackAt(work, loc->track);
            Clip& c = t->clips[loc->index];
            if (c.isGenerator() || c.mediaId != from || !editable(t)) continue;
            const bool video = loc->track.kind == TrackKind::Video;
            if (video ? !(m->hasVideo || m->kind == MediaKind::Image || m->kind == MediaKind::Sequence) : !m->hasAudio) continue;
            double sourceIn = c.sourceIn;
            if (byTimecode) {
                const MediaItem* was = p.findMedia(c.mediaId);
                if (!was || was->timecode < 0) return Result::fail("\"" + c.name + "\" has no timecode to match");
                // The same moment of the day: the new file's frame showing what the old one showed.
                sourceIn += (was->timecode - m->timecode) * fps;
            }
            if (sourceIn < -1e-6) return Result::fail("\"" + c.name + "\": the source does not reach back to the clip's start");
            const std::string name = c.name;
            const Clip fresh = makeClip(p, *m, loc->track.kind, work);
            if (c.mediaId != mediaId) c.channels = fresh.channels;  // another file's channels
            c.mediaId = mediaId;
            c.name = fresh.name;
            // (its markers are on source frames: moved as its source is, so each stays on the moment it marked; one on
            // a moment before the new file starts, in the old one's handles, is put on its first frame)
            if (const FrameTime moved = FrameTime(std::llround(std::max(0.0, sourceIn) - c.sourceIn)); moved != 0)
                for (Marker& k : c.markers) k.t = std::max<FrameTime>(0, k.t + moved);
            c.sourceIn = std::max(0.0, sourceIn);
            c.unrendered.clear();
            const FrameTime limit = sourceLimit(p, work, c);
            if (limit < kInfiniteFrames && srcHigh(c) > double(limit) + 1e-6)
                return Result::fail("\"" + name + "\": the source is too short for the clip");
            res.created.push_back(l);
        }
    }
    if (res.created.empty()) return Result::fail("Select clips that show media");
    s = std::move(work);
    res.applied = FrameTime(res.created.size());
    return res;
}

Result fitToFill(Project& p, Sequence& s, Id mediaId, double srcIn, double srcOut, FrameTime tlIn, FrameTime tlOut,
                 TrackRef videoTrack, TrackRef audioTrack) {
    const MediaItem* m = p.findMedia(mediaId);
    if (!m) return Result::fail("Unknown media");
    if (srcOut < srcIn || tlOut < tlIn) return Result::fail("Mark In and Out in the source and the timeline");
    const FrameTime len = tlOut - tlIn + 1;
    const double speed = (srcOut - srcIn + 1) / double(len);
    // The range is cleared on the tracks the media goes to, then it is placed at normal
    // speed and sped up or slowed down to fill it.
    std::vector<TrackRef> targets;
    if (m->hasVideo || m->kind == MediaKind::Image) targets.push_back(videoTrack);
    if (m->hasAudio && m->kind != MediaKind::Image) targets.push_back(audioTrack);
    liftRange(p, s, tlIn, tlOut + 1, targets);
    Result r = placeMedia(p, s, mediaId, tlIn, srcIn, srcIn + double(len), videoTrack, audioTrack, false);
    if (!r.ok) return r;
    for (Id id : r.created)
        if (Clip* c = clipById(s, id)) {
            c->speed = speed;
            c->duration = len;
        }
    r.applied = len;
    return r;
}

Result swapClip(Project& p, Sequence& s, Id clipId, bool withNext) {
    (void)p;
    const auto loc = locate(s, clipId);
    if (!loc) return Result::fail("No such clip");
    const Track* track = trackAt(s, loc->track);
    if (track->locked) return Result::fail("Clip is on a locked track");
    const size_t i = loc->index;
    if (withNext ? i + 1 >= track->clips.size() : i == 0)
        return Result::fail(withNext ? "There is no clip after it" : "There is no clip before it");
    const Clip a = track->clips[withNext ? i : i - 1], b = track->clips[withNext ? i + 1 : i];  // a is the earlier
    const bool adjacent = a.end() == b.start;
    const FrameTime da = b.end() - a.duration - a.start, db = a.start - b.start;
    // Each moves with the clips linked to it.
    struct Moving {
        TrackRef track;
        Clip clip;
    };
    std::vector<Moving> moving;
    std::set<Id> ids;
    for (const auto& [group, delta] : {std::pair{linkedClips(s, a.id), da}, std::pair{linkedClips(s, b.id), db}})
        for (Id id : group) {
            const auto l = locate(s, id);
            if (!l || ids.count(id)) continue;
            const Track* t = trackAt(s, l->track);
            if (t->locked) return Result::fail("A linked clip is on a locked track");
            Clip c = t->clips[l->index];
            c.start += delta;
            if (c.start < 0) return Result::fail("Clips would move before 0");
            moving.push_back({l->track, c});
            ids.insert(id);
        }
    // Room for each where it goes, with all of them lifted out.
    const std::vector<Id> ignore(ids.begin(), ids.end());
    for (size_t k = 0; k < moving.size(); ++k) {
        const Moving& m = moving[k];
        if (!trackEmpty(*trackAt(s, m.track), m.clip.start, m.clip.end(), ignore))
            return Result::fail("The clips linked to them would overlap other clips");
        for (size_t o = k + 1; o < moving.size(); ++o)
            if (moving[o].track == m.track && moving[o].clip.start < m.clip.end() && m.clip.start < moving[o].clip.end())
                return Result::fail("The clips linked to them would overlap each other");
    }
    std::set<TrackRef> tracksDone;
    for (const Moving& m : moving) {
        Track* t = trackAt(s, m.track);
        t->clips.erase(std::remove_if(t->clips.begin(), t->clips.end(), [&](const Clip& c) { return c.id == m.clip.id; }), t->clips.end());
        if (!tracksDone.insert(m.track).second) continue;
        // The dissolve between the two goes to their new edit (b now first); others on their edges go.
        std::vector<Transition> kept;
        for (Transition tr : t->transitions) {
            const bool aIn = ids.count(tr.clipA) > 0, bIn = ids.count(tr.clipB) > 0;
            if (!aIn && !bIn) kept.push_back(tr);
            else if (adjacent && aIn && bIn && tr.clipA != 0 && tr.clipB != 0) {
                std::swap(tr.clipA, tr.clipB);
                kept.push_back(tr);
            }
        }
        t->transitions = std::move(kept);
    }
    for (const Moving& m : moving) trackAt(s, m.track)->clips.push_back(m.clip);
    for (const Moving& m : moving) normalize(*trackAt(s, m.track));
    Result r;
    r.applied = withNext ? da : db;
    return r;
}

namespace {

// Names compared as people read them: letters without regard to case, runs of digits by their value ("Shot 9" before
// "Shot 10"). Negative, zero or positive.
int naturalCompare(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const bool da = std::isdigit(static_cast<unsigned char>(a[i])), db = std::isdigit(static_cast<unsigned char>(b[j]));
        if (da && db) {
            size_t ei = i, ej = j;
            while (ei < a.size() && std::isdigit(static_cast<unsigned char>(a[ei]))) ++ei;
            while (ej < b.size() && std::isdigit(static_cast<unsigned char>(b[ej]))) ++ej;
            size_t zi = i, zj = j;  // (leading zeros do not count)
            while (zi + 1 < ei && a[zi] == '0') ++zi;
            while (zj + 1 < ej && b[zj] == '0') ++zj;
            if (ei - zi != ej - zj) return ei - zi < ej - zj ? -1 : 1;
            if (const int c = a.compare(zi, ei - zi, b, zj, ej - zj); c != 0) return c < 0 ? -1 : 1;
            i = ei, j = ej;
            continue;
        }
        const int ca = std::tolower(static_cast<unsigned char>(a[i])), cb = std::tolower(static_cast<unsigned char>(b[j]));
        if (ca != cb) return ca < cb ? -1 : 1;
        ++i, ++j;
    }
    if (i < a.size()) return 1;
    if (j < b.size()) return -1;
    return 0;
}

}  // namespace

Result sortClips(Project& p, Sequence& s, TrackRef tr, const std::vector<Id>& chosen, SortKey key, bool descending) {
    const Track* track = trackAt(s, tr);
    if (!track) return Result::fail("No such track");
    if (track->locked) return Result::fail("The track is locked");
    // The clips to sort, in timeline order.
    std::vector<Clip> items;
    const std::set<Id> picked(chosen.begin(), chosen.end());
    for (const Clip& c : track->clips)
        if (picked.empty() || picked.count(c.id)) items.push_back(c);
    if (items.size() < 2) return Result::fail("Choose two clips or more on one track to sort");
    const FrameTime from = items.front().start, to = items.back().end();
    for (const Clip& c : track->clips)
        if (c.start < to && c.end() > from && !std::any_of(items.begin(), items.end(), [&](const Clip& i) { return i.id == c.id; }))
            return Result::fail("Other clips lie between the ones chosen: choose clips next to each other");

    // What each is sorted by.
    const double fps = s.fpsValue() > 0 ? s.fpsValue() : 30.0;
    auto meta = [&](const Clip& c, std::initializer_list<const char*> keys) -> std::string {
        if (const MediaItem* m = p.findMedia(c.mediaId))
            for (const char* k : keys)
                if (const auto it = m->metadata.find(k); it != m->metadata.end() && !it->second.empty()) return it->second;
        return {};
    };
    auto timecode = [&](const Clip& c) {
        const MediaItem* m = p.findMedia(c.mediaId);
        return (m && m->timecode >= 0 ? m->timecode : 0.0) + double(c.sourceIn) / fps;
    };
    auto compare = [&](const Clip& a, const Clip& b) -> int {
        auto byTimecode = [&] {
            const double ta = timecode(a), tb = timecode(b);
            return std::fabs(ta - tb) < 1e-6 ? 0 : ta < tb ? -1 : 1;
        };
        switch (key) {
            case SortKey::Name: return naturalCompare(a.name, b.name);
            case SortKey::Timecode: return byTimecode();
            case SortKey::Reel: {
                if (const int c = naturalCompare(meta(a, {"tape", "reel"}), meta(b, {"tape", "reel"})); c != 0) return c;
                return byTimecode();
            }
            case SortKey::Take: {
                if (const int c = naturalCompare(meta(a, {"scene"}), meta(b, {"scene"})); c != 0) return c;
                if (const int c = naturalCompare(meta(a, {"take"}), meta(b, {"take"})); c != 0) return c;
                return byTimecode();
            }
        }
        return 0;
    };
    std::vector<Clip> sorted = items;
    std::stable_sort(sorted.begin(), sorted.end(), [&](const Clip& a, const Clip& b) {
        const int c = compare(a, b);
        return descending ? c > 0 : c < 0;
    });
    // Back to back from the first one's start; the rest of the track moves by the gaps closed.
    std::map<Id, FrameTime> shift;
    FrameTime cursor = from;
    for (const Clip& c : sorted) {
        shift[c.id] = cursor - c.start;
        cursor += c.duration;
    }
    const FrameTime closed = cursor - to;

    struct Moving {
        TrackRef track;
        Clip clip;
    };
    std::vector<Moving> moving;
    std::set<Id> ids;
    std::set<TrackRef> touched{tr};
    // Each clip moves with the sorted clip it belongs to: a sorted clip by its own place, and a clip linked to sorted
    // ones (which may be linked to each other too) with the one it lies alongside most (sound under its picture).
    auto follows = [&](const Clip& c) -> Id {
        if (shift.count(c.id)) return c.id;
        Id best = 0;
        FrameTime most = -1, nearest = 0;
        for (const Clip& item : items) {
            const std::vector<Id> group = linkedClips(s, item.id);
            if (std::find(group.begin(), group.end(), c.id) == group.end()) continue;
            const FrameTime overlap = std::max<FrameTime>(0, std::min(c.end(), item.end()) - std::max(c.start, item.start));
            const FrameTime gap = c.start > item.start ? c.start - item.start : item.start - c.start;
            if (overlap > most || (overlap == most && gap < nearest)) best = item.id, most = overlap, nearest = gap;
        }
        return best;
    };
    for (const Clip& item : items)
        for (Id id : linkedClips(s, item.id)) {
            const auto l = locate(s, id);
            if (!l || ids.count(id)) continue;
            const Track* t = trackAt(s, l->track);
            if (t->locked) return Result::fail("A linked clip is on a locked track");
            Clip c = t->clips[l->index];
            const Id lead = follows(c);
            c.start += shift[lead ? lead : item.id];
            if (c.start < 0) return Result::fail("Clips would move before 0");
            moving.push_back({l->track, c});
            ids.insert(id);
            touched.insert(l->track);
        }
    if (closed != 0) {
        const std::vector<TrackRef> primary(touched.begin(), touched.end());
        for (TrackRef r : rippleTracks(s, primary)) {
            const Track* t = trackAt(s, r);
            if (!t || t->locked) continue;
            for (const Clip& c : t->clips)
                if (c.start >= to && !ids.count(c.id)) {
                    Clip moved = c;
                    moved.start += closed;
                    moving.push_back({r, moved});
                    ids.insert(c.id);
                    touched.insert(r);
                }
        }
    }
    // Lifted out and put back where they go: nothing may overlap.
    std::map<TrackRef, std::vector<Clip>> after;
    for (TrackRef r : touched) {
        std::vector<Clip>& clips = after[r];
        for (const Clip& c : trackAt(s, r)->clips)
            if (!ids.count(c.id)) clips.push_back(c);
    }
    for (const Moving& m : moving) after[m.track].push_back(m.clip);
    for (auto& [r, clips] : after) {
        std::sort(clips.begin(), clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
        for (size_t k = 1; k < clips.size(); ++k)
            if (clips[k].start < clips[k - 1].end()) return Result::fail("The clips linked to them would overlap other clips");
    }
    for (auto& [r, clips] : after) {
        Track* t = trackAt(s, r);
        std::map<Id, const Clip*> byId;
        for (const Clip& c : clips) byId[c.id] = &c;
        // A transition stays where its clips are still neighbours in the same order (one on a clip's own edge, with it).
        std::vector<Transition> kept;
        for (const Transition& x : t->transitions) {
            const bool a = x.clipA && ids.count(x.clipA), b = x.clipB && ids.count(x.clipB);
            if (!a && !b) {
                kept.push_back(x);
                continue;
            }
            if (!x.clipA || !x.clipB) {
                kept.push_back(x);
                continue;
            }
            const auto ia = byId.find(x.clipA), ib = byId.find(x.clipB);
            if (ia != byId.end() && ib != byId.end() && ia->second->end() == ib->second->start) kept.push_back(x);
        }
        t->clips = std::move(clips);
        t->transitions = std::move(kept);
        normalize(*t);
    }
    Result r;
    r.applied = closed;
    return r;
}

std::vector<Id> clipsFrom(const Sequence& s, FrameTime frame, std::optional<TrackRef> track) {
    std::vector<Id> out;
    for (TrackRef r : allTracks(s)) {
        if (track && !(*track == r)) continue;
        for (const Clip& c : trackAt(s, r)->clips)
            if (c.start >= frame) out.push_back(c.id);
    }
    return out;
}

Id duplicateSequence(Project& p, Id id, const std::string& name, std::map<Id, Id>* clipIds) {
    const Sequence* src = p.findSequence(id);
    if (!src) return 0;
    Sequence s = *src;
    s.id = p.newId();
    s.name = name.empty() ? src->name + " Copy" : name;
    std::map<Id, Id> clips, groups, buses, trackIds;
    // Effect ids are not unique within a sequence (a split clip's halves share them), so a clip's are found by both.
    std::map<std::pair<Id, Id>, Id> effects;
    auto renew = [&](Effect& e) {
        if (e.id) e.id = p.newId();
    };
    for (Bus& b : s.buses) {
        const Id fresh = p.newId();
        buses[b.id] = fresh;
        b.id = fresh;
        for (Effect& e : b.effects) renew(e);
    }
    for (Effect& e : s.masterEffects) renew(e);
    for (CaptionTrack& ct : s.captionTracks) ct.id = p.newId();
    // Colour groups: their ids own their grades' effect chains, so the copy's are its own (clips follow below).
    std::map<Id, Id> colorGroups;
    for (ColorGroup& g : s.colorGroups) {
        const Id fresh = p.newId();
        colorGroups[g.id] = fresh;
        g.id = fresh;
        g.postId = p.newId();
        for (Effect& e : g.pre) renew(e);
        for (Effect& e : g.post) renew(e);
    }
    for (ColorGroup& g : s.colorGroups)
        if (g.parent) g.parent = colorGroups.count(g.parent) ? colorGroups[g.parent] : 0;
    // Shared grade nodes likewise (their ids own their effects).
    std::map<Id, Id> sharedNodes;
    for (SharedNode& n : s.sharedNodes) {
        const Id fresh = p.newId();
        sharedNodes[n.id] = fresh;
        n.id = fresh;
        for (Effect& e : n.effects) renew(e);
    }
    auto remapShared = [&](GradeGraph& g) {
        forEachGradeNode(g, [&](GradeNode& n) {
            if (n.shared) n.shared = sharedNodes.count(n.shared) ? sharedNodes[n.shared] : 0;
        });
    };
    for (ColorGroup& g : s.colorGroups) {
        remapShared(g.preGrade);
        remapShared(g.postGrade);
    }
    for (auto* tracks : {&s.videoTracks, &s.audioTracks})
        for (Track& t : *tracks) {
            {
                const Id fresh = p.newId();
                trackIds[t.id] = fresh;
                t.id = fresh;
            }
            if (t.output) t.output = buses.count(t.output) ? buses[t.output] : 0;
            // Sends go to the copy's buses (none to a bus that was not copied).
            for (Send& sd : t.sends) sd.bus = buses.count(sd.bus) ? buses[sd.bus] : 0;
            std::erase_if(t.sends, [](const Send& sd) { return !sd.bus; });
            for (Effect& e : t.effects) renew(e);
            // Its clips and transitions, and its other versions' likewise (what they name of the sequence: below).
            auto renewClips = [&](std::vector<Clip>& list, std::vector<Transition>& trs) {
                for (Clip& c : list) {
                    const Id fresh = p.newId();
                    clips[c.id] = fresh;
                    std::map<Id, Id> inside;
                    freshClipIds(p, c, &inside);
                    for (const auto& [was, now] : inside) effects[{c.id, was}] = now;
                    c.id = fresh;
                    if (c.linkGroup) {
                        auto [it, added] = groups.try_emplace(c.linkGroup, 0);
                        if (added) it->second = p.newId();
                        c.linkGroup = it->second;
                    }
                    if (c.colorGroup) c.colorGroup = colorGroups.count(c.colorGroup) ? colorGroups[c.colorGroup] : 0;
                    remapShared(c.grade);
                    for (GradeVersion& v : c.gradeVersions) remapShared(v.grade);
                }
                for (Transition& tr : trs) {
                    tr.id = p.newId();
                    renew(tr.params);
                    if (tr.clipA) tr.clipA = clips.count(tr.clipA) ? clips[tr.clipA] : 0;
                    if (tr.clipB) tr.clipB = clips.count(tr.clipB) ? clips[tr.clipB] : 0;
                }
            };
            renewClips(t.clips, t.transitions);
            for (TrackVersion& v : t.versions) renewClips(v.clips, v.transitions);
            std::map<Id, Id> lanes;
            for (TakeLane& l : t.lanes) lanes[l.id] = p.newId(), l.id = lanes[l.id];
            for (SamplerPass& ps : t.sampler.passes) ps.lane = lanes.count(ps.lane) ? lanes[ps.lane] : 0;
            std::erase_if(t.sampler.passes, [](const SamplerPass& ps) { return !ps.lane; });
        }
    // A sampler's slots sent to other tracks, and the parts they recorded there, follow the tracks to their copies.
    for (Track& t : s.audioTracks) {
        for (SamplerSlot& sl : t.sampler.pads)
            if (sl.output) sl.output = trackIds.count(sl.output) ? trackIds[sl.output] : 0;
        for (SamplerPass& ps : t.sampler.passes)
            if (ps.track) ps.track = trackIds.count(ps.track) ? trackIds[ps.track] : 0;
    }
    for (AdrCue& q : s.adrCues) {
        q.id = p.newId();
        q.clip = clips.count(q.clip) ? clips[q.clip] : 0;
    }
    for (VfxShotRecord& v : s.vfxShots) v.clip = clips.count(v.clip) ? clips[v.clip] : 0;
    // A graphic's published fields follow their clips and effects to the copies.
    for (TemplateField& f : s.fields) {
        const auto effect = effects.find({f.clip, f.effect});
        if (f.effect && effect == effects.end()) f.clip = 0;
        if (f.effect) f.effect = effect != effects.end() ? effect->second : 0;
        f.clip = clips.count(f.clip) ? clips[f.clip] : 0;
    }
    // Settings naming a track (a compressor's or gate's sidechain) follow it to its copy.
    std::map<std::string, std::string> tracks;
    for (size_t k = 0; k < s.audioTracks.size() && k < src->audioTracks.size(); ++k)
        tracks[std::to_string(src->audioTracks[k].id)] = std::to_string(s.audioTracks[k].id);
    std::map<std::string, std::string> videoTracks;
    for (size_t k = 0; k < s.videoTracks.size() && k < src->videoTracks.size(); ++k)
        videoTracks[std::to_string(src->videoTracks[k].id)] = std::to_string(s.videoTracks[k].id);
    auto retarget = [&](Effect& e) {
        const EffectInfo* info = e.type.empty() ? nullptr : findEffectInfo(e.type);
        if (!info) return;
        std::vector<std::string> names;
        for (const StringParamInfo& sp : info->strings)
            if (sp.kind == StringKind::Track) names.push_back(sp.name);
        if (e.type == "plugin") names.push_back("sidechain");  // a plugin's key input (audio/PluginEffect.h)
        for (const std::string& name : names) {
            auto it = e.strings.find(name);
            if (it == e.strings.end() || it->second.empty()) continue;
            const auto to = tracks.find(it->second);
            it->second = to == tracks.end() ? std::string() : to->second;
        }
        // An OpenFX plugin's input on a video track follows it too, as does an open surface's picture.
        if (e.type == "ofx" || e.type == "model3d" || e.type == "title3d")
            for (auto& [k, v] : e.strings)
                if (v.rfind("track:", 0) == 0 && isPictureInput(e, k)) {
                    const auto to = videoTracks.find(v.substr(6));
                    v = to == videoTracks.end() ? std::string() : "track:" + to->second;
                }
    };
    // What a clip names of the sequence: tracks in its effects (its grades put aside and its compositing nodes included),
    // the dialogue its music ducks under, the clip a compositing node follows.
    auto namesOf = [&](Clip& c) {
        forEachEffect(c, retarget);
        for (CompositeNode& n : c.composite.nodes)
            if (n.follow) n.follow = clips.count(n.follow) ? clips[n.follow] : 0;
        if (c.duck)
            for (Id& t : c.duck->tracks) t = trackIds.count(t) ? trackIds[t] : 0;
    };
    auto follow = [&](Clip& c) {
        namesOf(c);
        changeOriginal(c, namesOf);
    };
    for (Bus& b : s.buses)
        for (Effect& e : b.effects) retarget(e);
    for (Effect& e : s.masterEffects) retarget(e);
    for (auto* list : {&s.videoTracks, &s.audioTracks})
        for (Track& t : *list) {
            for (Effect& e : t.effects) retarget(e);
            for (Clip& c : t.clips) follow(c);
            for (TrackVersion& v : t.versions)
                for (Clip& c : v.clips) follow(c);
        }
    const Id out = s.id;
    // Its own item in the media bin, beside the original's.
    MediaItem m;
    m.id = p.newId();
    m.kind = MediaKind::Sequence;
    m.name = s.name;
    m.sequenceId = out;
    m.hasVideo = m.hasAudio = true;
    m.width = s.width;
    m.height = s.height;
    m.fps = s.fps;
    for (const MediaItem& o : p.media)
        if (o.kind == MediaKind::Sequence && o.sequenceId == id) m.bin = o.bin;
    p.sequences.push_back(std::move(s));
    p.media.push_back(std::move(m));
    if (clipIds) *clipIds = std::move(clips);
    return out;
}

namespace {
Result removeTransitionHere(Sequence& s, Id transitionId);
Result setTransitionDurationHere(Sequence& s, Id transitionId, FrameTime duration);
}  // namespace

Result removeTransition(Sequence& s, Id transitionId) {
    const std::vector<Id> mates = transitionMates(s, transitionId);
    Result r = removeTransitionHere(s, transitionId);
    if (r.ok)
        for (Id m : mates) removeTransitionHere(s, m);
    return r;
}

Result setTransitionDuration(Sequence& s, Id transitionId, FrameTime duration) {
    const std::vector<Id> mates = transitionMates(s, transitionId);
    Result r = setTransitionDurationHere(s, transitionId, duration);
    if (r.ok)
        for (Id m : mates) setTransitionDurationHere(s, m, r.applied);
    return r;
}

namespace {

Result removeTransitionHere(Sequence& s, Id transitionId) {
    for (TrackRef r : allTracks(s)) {
        Track* t = trackAt(s, r);
        auto it = std::find_if(t->transitions.begin(), t->transitions.end(),
                               [&](const Transition& tr) { return tr.id == transitionId; });
        if (it != t->transitions.end()) {
            if (t->locked) return Result::fail("Track is locked");
            t->transitions.erase(it);
            return {};
        }
    }
    return Result::fail("Unknown transition");
}

}  // namespace

Transition* transitionById(Sequence& s, Id id, TrackRef* where) {
    for (TrackRef r : allTracks(s)) {
        Track* t = trackAt(s, r);
        for (auto& tr : t->transitions)
            if (tr.id == id) {
                if (where) *where = r;
                return &tr;
            }
    }
    return nullptr;
}

namespace {

Result setTransitionDurationHere(Sequence& s, Id transitionId, FrameTime duration) {
    TrackRef where;
    Transition* tr = transitionById(s, transitionId, &where);
    if (!tr) return Result::fail("Unknown transition");
    Track* t = trackAt(s, where);
    if (t->locked) return Result::fail("Track is locked");
    // The room it has: half of each clip for a dissolve (it is centred on the cut), the whole clip for a fade.
    FrameTime room = std::numeric_limits<FrameTime>::max();
    for (const Clip& c : t->clips) {
        if (c.id != tr->clipA && c.id != tr->clipB) continue;
        room = std::min(room, tr->clipA && tr->clipB ? 2 * c.duration : c.duration);
    }
    if (room == std::numeric_limits<FrameTime>::max()) return Result::fail("The transition's clips are gone");
    tr->duration = std::clamp<FrameTime>(duration, 2, std::max<FrameTime>(2, room));
    tr->params.params.erase("seconds");  // a take comp's short crossfade (core/TakeLanes.h) now as long as drawn
    Result r;
    r.applied = tr->duration;
    return r;
}

}  // namespace

bool transitionRange(const Track& t, const Transition& tr, FrameTime& from, FrameTime& to) {
    FrameTime cut = -1;
    for (const auto& c : t.clips) {
        if (tr.clipA && c.id == tr.clipA) cut = c.end();
        if (!tr.clipA && tr.clipB && c.id == tr.clipB) cut = c.start;
    }
    return transitionRange(cut, tr, from, to);
}

bool transitionRange(FrameTime cut, const Transition& tr, FrameTime& from, FrameTime& to) {
    if (cut < 0) return false;
    if (tr.clipA && tr.clipB) {
        from = cut - tr.duration / 2;
        to = from + tr.duration;
    } else if (tr.clipA) {  // fade out: lives inside the clip's tail
        from = cut - tr.duration;
        to = cut;
    } else {  // fade in: lives inside the clip's head
        from = cut;
        to = cut + tr.duration;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Tracks & markers

TrackRef addTrack(Project& p, Sequence& s, TrackKind kind) {
    auto& list = listFor(s, kind);
    std::string name = (kind == TrackKind::Video ? "V" : "A") + std::to_string(list.size() + 1);
    list.push_back(makeTrack(p, kind, name));
    return {kind, int(list.size()) - 1};
}

Result removeTrack(Sequence& s, TrackRef r) {
    auto& list = listFor(s, r.kind);
    if (r.index < 0 || r.index >= int(list.size())) return Result::fail("No such track");
    if (list.size() <= 1) return Result::fail("A sequence needs at least one track of each kind");
    list.erase(list.begin() + r.index);
    return {};
}

void addMarker(Sequence& s, Marker m) {
    removeMarkerAt(s, m.t);
    s.markers.push_back(std::move(m));
    std::sort(s.markers.begin(), s.markers.end(), [](const Marker& a, const Marker& b) { return a.t < b.t; });
}

bool removeMarkerAt(Sequence& s, FrameTime frame) {
    auto it = std::find_if(s.markers.begin(), s.markers.end(), [&](const Marker& m) { return m.t == frame; });
    if (it == s.markers.end()) return false;
    s.markers.erase(it);
    return true;
}

bool addClipMarker(Sequence& s, Id id, FrameTime at, Marker m) {
    Clip* c = clipById(s, id);
    if (!c || !c->contains(at)) return false;
    m.t = FrameTime(std::llround(c->sourceFrameAt(at)));
    std::erase_if(c->markers, [&](const Marker& x) { return x.t == m.t; });
    c->markers.push_back(std::move(m));
    std::sort(c->markers.begin(), c->markers.end(), [](const Marker& a, const Marker& b) { return a.t < b.t; });
    return true;
}

bool removeClipMarkerAt(Sequence& s, Id id, FrameTime at) {
    Clip* c = clipById(s, id);
    if (!c) return false;
    const size_t before = c->markers.size();
    std::erase_if(c->markers, [&](const Marker& m) { return c->markerFrame(m) == at; });
    return c->markers.size() != before;
}

// ---------------------------------------------------------------------------
// Snapping & navigation

std::vector<FrameTime> snapPoints(const Sequence& s, const std::vector<Id>& exclude, bool includePlayhead) {
    const bool useSet = exclude.size() > 8;
    std::unordered_set<Id> skip;
    if (useSet) skip.insert(exclude.begin(), exclude.end());
    std::vector<FrameTime> pts;
    const std::vector<TrackRef> tracks = allTracks(s);
    size_t clipCount = 0;
    for (TrackRef r : tracks) clipCount += trackAt(s, r)->clips.size();
    pts.reserve(clipCount * 2 + s.markers.size() + 4);
    pts.push_back(0);
    for (TrackRef r : tracks)
        for (const auto& c : trackAt(s, r)->clips) {
            if (useSet ? skip.count(c.id) != 0 : std::find(exclude.begin(), exclude.end(), c.id) != exclude.end()) continue;
            pts.push_back(c.start);
            pts.push_back(c.end());
        }
    for (const auto& m : s.markers) pts.push_back(m.t);
    if (includePlayhead) pts.push_back(s.playhead);
    if (s.inPoint >= 0) pts.push_back(s.inPoint);
    if (s.outPoint >= 0) pts.push_back(s.outPoint);
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    return pts;
}

FrameTime snap(const std::vector<FrameTime>& points, FrameTime frame, FrameTime tolerance, bool* snapped) {
    FrameTime best = frame;
    FrameTime bestDist = tolerance + 1;
    for (FrameTime pt : points) {
        FrameTime d = std::llabs(pt - frame);
        if (d < bestDist) {
            bestDist = d;
            best = pt;
        }
    }
    if (snapped) *snapped = bestDist <= tolerance;
    return bestDist <= tolerance ? best : frame;
}

FrameTime nextEdit(const Sequence& s, FrameTime frame) {
    FrameTime best = -1;
    for (FrameTime pt : snapPoints(s, {}, false))
        if (pt > frame && (best < 0 || pt < best)) best = pt;
    return best < 0 ? frame : best;
}

FrameTime prevEdit(const Sequence& s, FrameTime frame) {
    FrameTime best = -1;
    for (FrameTime pt : snapPoints(s, {}, false))
        if (pt < frame && pt > best) best = pt;
    return best < 0 ? 0 : best;
}

Rational sequenceRateFor(Rational fps) {
    if (!fps.valid()) return fps;
    const double f = fps.toDouble();
    auto standard = [](double x) {
        for (double r : {24.0, 25.0, 30.0, 48.0, 50.0, 60.0})
            if (std::fabs(x / r - 1) < 0.0005 || std::fabs(x * 1.001 / r - 1) < 0.0005) return true;
        return false;
    };
    auto over = [](int64_t num, int64_t den) {
        const int64_t g = std::gcd(num, den);
        return Rational{int(num / g), int(den / g)};
    };
    if (f > 60.5) {
        for (int n = 2; n <= 10; ++n)
            if (f / n < 60.5 && standard(f / n)) return over(fps.num, int64_t(fps.den) * n);
    } else if (f < 23) {
        for (int n = 2; n <= 30; ++n)
            if (standard(f * n)) return over(int64_t(fps.num) * n, fps.den);
    }
    return fps;
}

bool matchSequenceToMedia(Sequence& s, const MediaItem& m) {
    if (s.duration() > 0 || m.kind != MediaKind::Video || !m.hasVideo) return false;
    if (m.width <= 0 || m.height <= 0) return false;
    bool changed = false;
    // HDR footage is cut in its own colour space, not squeezed into the Rec.709 a new sequence starts in (where that has
    // been chosen otherwise, or graded scene-referred, it stays); an export to share is tone mapped from it.
    const std::string& space = m.colorOverride.empty() ? m.colorSpace : m.colorOverride;
    if ((space == "rec2100hlg" || space == "rec2100pq") && s.colorSpace == "rec709" && !s.colorSpaceChosen && s.workingSpace.empty() && s.outputTransform.empty()) {
        s.colorSpace = space;
        changed = true;
    }
    int w = m.width + (m.width & 1), h = m.height + (m.height & 1);
    if (s.width != w || s.height != h) {
        s.width = w;
        s.height = h;
        changed = true;
    }
    const Rational fps = sequenceRateFor(m.fps);
    if (fps.valid() && fps.toDouble() >= 1 && fps.toDouble() <= 240 && !(s.fps == fps)) {
        // What is marked on it stays at the same moment.
        const double k = fps.toDouble() / std::max(1e-6, s.fps.toDouble());
        auto moved = [k](FrameTime t) { return t < 0 ? t : FrameTime(std::llround(double(t) * k)); };
        // (the In to Out it covers: up to the Out frame's end)
        if (s.outPoint >= 0) s.outPoint = std::max<FrameTime>(0, moved(s.outPoint + 1) - 1);
        s.playhead = moved(s.playhead);
        s.inPoint = moved(s.inPoint);
        for (Marker& mk : s.markers) mk.t = moved(mk.t), mk.duration = moved(mk.duration);
        s.fps = fps;
        changed = true;
    }
    return changed;
}

// ---------------------------------------------------------------------------
// Nesting

Result replaceWithRender(Sequence& s, Id clipId, Id media) {
    Clip* c = clipById(s, clipId);
    if (!c) return Result::fail("No such clip");
    if (c->unrendered.empty()) c->unrendered = clipToJsonString(*c);
    c->mediaId = media;
    c->sourceIn = 0;
    c->speed = 1;
    c->reverse = false;
    c->effects.clear();
    c->timing.params.clear();  // a speed ramp is in the render too
    c->generator = Effect{};      // a title or matte is now footage
    // And so is its node graph's picture: the whole frame as it plays, the clip's own movement inside it.
    if (!c->composite.empty()) c->motion = makeEffect("transform", c->motion.id);
    c->composite = {};
    return {};
}

Result restoreUnrendered(Sequence& s, Id clipId) {
    Clip* c = clipById(s, clipId);
    if (!c || c->unrendered.empty()) return Result::fail("This clip was not rendered");
    Clip orig;
    if (!clipFromJsonString(c->unrendered, orig)) return Result::fail("The original clip could not be read");
    // Trims since rendering moved sourceIn along the rendered file, which starts where the original did.
    const double trimmed = c->sourceIn;
    c->mediaId = orig.mediaId;
    c->speed = orig.speed;
    c->reverse = orig.reverse;
    c->sourceIn = orig.reverse ? orig.sourceIn + (double(orig.duration) - double(c->duration) - trimmed) * orig.speed
                               : orig.sourceIn + trimmed * orig.speed;
    c->effects = orig.effects;
    c->timing = orig.timing;
    c->generator = orig.generator;
    // (a graph checked as one loaded from a project is: the copy kept in the clip is as untrusted)
    if (!orig.composite.empty() && !validComposite(orig.composite)) orig.composite = {};
    if (!orig.composite.empty()) c->motion = orig.motion;
    c->composite = orig.composite;
    c->unrendered.clear();
    return {};
}

std::vector<Effect>* effectChain(Sequence& s, Id owner, FrameTime* origin) {
    if (origin) *origin = 0;
    if (!owner) return nullptr;
    if (owner == s.id) return &s.masterEffects;
    for (auto& t : s.audioTracks)
        if (t.id == owner) return &t.effects;
    for (auto& b : s.buses)
        if (b.id == owner) return &b.effects;
    if (Clip* c = clipById(s, owner)) {
        if (origin) *origin = c->start;
        return &c->effects;
    }
    for (auto& g : s.colorGroups) {
        if (g.id == owner) return &g.pre;
        if (g.postId == owner) return &g.post;
    }
    for (auto& n : s.sharedNodes)
        if (n.id == owner) return &n.effects;
    Clip* holder = nullptr;
    if (CompositeNode* n = compositeNodeByOwner(s, owner, &holder)) {  // a compositing node's (core/CompositeGraph.h)
        if (origin) *origin = holder->start;
        return &n->effects;
    }
    return nullptr;
}

Effect* ownedEffect(Sequence& s, Id owner, Id effect, FrameTime* origin) {
    std::vector<Effect>* chain = effectChain(s, owner, origin);
    if (!chain) return nullptr;
    for (Effect& e : *chain)
        if (e.id == effect) return &e;
    // A compositing input's generator (a title, a model) is its node's too.
    if (CompositeNode* n = compositeNodeByOwner(s, owner); n && n->source == "generator" && n->generator.id == effect)
        return &n->generator;
    return nullptr;
}

namespace {
// The clips `all` (linked partners already included) moved into a new sequence of the same tracks, from frame `lo`,
// and replaced by one compound clip of it from `lo` to `hi`; with `pictureIfAny`, the compound has a picture only
// when one of them has (a range of sound alone nests as sound).
// How the nested sound is mixed so it sounds as it did (Nest In to Out): each audio track's fader as far as it differs
// from the track the compound plays through, or, for tracks mixed apart, each outer track's own settings carried in and
// the compound's sound put on `target`, a track that changes nothing.
struct NestAudio {
    std::map<int, double> faderDb;
    std::map<int, Track> carry;  // (copies, without their clips)
    int target = -1;             // the audio track for the compound's sound; -1 the lowest one used
};

Result nestClips(Project& p, Sequence& s, const std::vector<Id>& all, const std::string& name, FrameTime lo, FrameTime hi,
                 bool pictureIfAny, const NestAudio* audio = nullptr) {
    const Id outerId = s.id;  // `s` lives in p.sequences, which we append to below
    Sequence nested = makeSequence(p, name, s.width, s.height, s.fps, int(s.videoTracks.size()),
                                   int(s.audioTracks.size()));
    nested.sampleRate = s.sampleRate;
    // (the same speakers, and fold-down to stereo: a 5.1 or ambisonic mix nests as one)
    nested.audioLayout = s.audioLayout;
    nested.downmixCentreDb = s.downmixCentreDb, nested.downmixSurroundDb = s.downmixSurroundDb;
    nested.colorSpace = s.colorSpace;  // same working space: the clips are not converted twice
    nested.colorSpaceChosen = s.colorSpaceChosen;
    nested.hdrPeakNits = s.hdrPeakNits;
    // The same kind of picture: stereo clips keep their depth, 360° footage stays whole.
    nested.stereo3d = s.stereo3d;
    nested.spherical = s.spherical;
    nested.vr180 = s.vr180;
    bool hasAudio = false;
    for (Id id : all) {
        auto loc = locate(s, id);
        Track* src = trackAt(s, loc->track);
        Clip c = src->clips[loc->index];
        c.start -= lo;
        adoptSharedNodes(p, nested, sharedNodesUsed(s, c));  // (its shared colour nodes go in with it)
        Track* dst = trackAt(nested, loc->track);
        dst->clips.push_back(c);
        if (loc->track.kind == TrackKind::Audio) hasAudio = true;
        // Carry transitions between nested clips.
        for (const auto& tr : src->transitions) {
            bool aIn = tr.clipA == 0 || std::find(all.begin(), all.end(), tr.clipA) != all.end();
            bool bIn = tr.clipB == 0 || std::find(all.begin(), all.end(), tr.clipB) != all.end();
            bool involves = tr.clipA == c.id || tr.clipB == c.id;
            if (involves && aIn && bIn &&
                std::none_of(dst->transitions.begin(), dst->transitions.end(), [&](const Transition& o) { return o.id == tr.id; }))
                dst->transitions.push_back(tr);
        }
    }
    for (auto* list : {&nested.videoTracks, &nested.audioTracks})
        for (auto& t : *list) normalize(t);
    // (each audio track's fader as far as it differs from the track the compound will play through)
    if (audio)
        for (const auto& [index, db] : audio->faderDb)
            if (index >= 0 && size_t(index) < nested.audioTracks.size()) nested.audioTracks[size_t(index)].volumeDb = db;
    // (or the outer track's own mix: fader with its folder's, pan, inserts and automation, keyed from the nest's start)
    if (audio)
        for (const auto& [index, from] : audio->carry) {
            if (index < 0 || size_t(index) >= nested.audioTracks.size()) continue;
            Track& t = nested.audioTracks[size_t(index)];
            const double folder = folderGain(s, TrackKind::Audio, from.folder);
            t.volumeDb = from.volumeDb + folder;
            t.pan = from.pan;
            t.surround = from.surround;
            t.automation = from.automation;
            t.volumeAuto = from.volumeAuto, t.panAuto = from.panAuto, t.volumeTrim = from.volumeTrim, t.muteAuto = from.muteAuto;
            t.surroundXAuto = from.surroundXAuto, t.surroundYAuto = from.surroundYAuto, t.surroundZAuto = from.surroundZAuto;
            for (Keyframe& k : t.volumeAuto.keys) k.v += folder;
            for (Param* lane : {&t.volumeAuto, &t.panAuto, &t.volumeTrim, &t.muteAuto, &t.surroundXAuto, &t.surroundYAuto, &t.surroundZAuto}) {
                for (Keyframe& k : lane->keys) k.t -= lo;
                if (!lane->expr.empty()) lane->exprFrom -= lo;
            }
            t.effects = from.effects;
            for (Effect& e : t.effects) {
                e.id = p.newId();
                shiftParamKeys(e, -lo);
            }
        }

    // Lowest video / audio track used by the selection.
    int vIdx = int(s.videoTracks.size()), aIdx = int(s.audioTracks.size());
    for (Id id : all) {
        auto loc = locate(s, id);
        if (loc->track.kind == TrackKind::Video) vIdx = std::min(vIdx, loc->track.index);
        else aIdx = std::min(aIdx, loc->track.index);
    }
    removeClips(p, s, all, false);

    MediaItem m;
    m.id = p.newId();
    m.kind = MediaKind::Sequence;
    m.name = name;
    m.sequenceId = nested.id;
    m.hasVideo = true;
    m.hasAudio = hasAudio;
    m.width = s.width;
    m.height = s.height;
    m.fps = s.fps;
    m.duration = double(hi - lo) / s.fpsValue();
    p.sequences.push_back(std::move(nested));
    p.media.push_back(m);
    Sequence& sq = *p.findSequence(outerId);
    const bool hasVideo = vIdx < int(sq.videoTracks.size());
    if (vIdx >= int(sq.videoTracks.size())) vIdx = 0;
    if (aIdx >= int(sq.audioTracks.size())) aIdx = 0;
    if (audio && audio->target >= 0 && audio->target < int(sq.audioTracks.size())) aIdx = audio->target;
    Result placed = placeMedia(p, sq, m.id, lo, 0, double(hi - lo), {TrackKind::Video, vIdx}, {TrackKind::Audio, aIdx}, false,
                               hasVideo || !pictureIfAny, true);
    // A range that ends in an empty stretch: the nested sequence ends at its last clip, and the compound is as long as
    // the range all the same (past the last clip it shows and plays nothing, as the gap did).
    if (placed.ok) {
        Sequence& now = *p.findSequence(outerId);
        for (Id id : placed.created)
            if (Clip* c = clipById(now, id); c && c->duration < hi - lo) c->duration = hi - lo;
    }
    return placed;
}
}  // namespace

Result makeCompound(Project& p, Sequence& s, const std::vector<Id>& ids, const std::string& name) {
    std::vector<Id> all = expandLinks(s, ids);
    if (all.empty()) return Result::fail("Select clips to nest");
    FrameTime lo = std::numeric_limits<FrameTime>::max(), hi = 0;
    for (Id id : all) {
        const Clip* c = clipById(s, id);
        lo = std::min(lo, c->start);
        hi = std::max(hi, c->end());
    }
    return nestClips(p, s, all, name, lo, hi, false);
}

namespace {
// "V2" or "A1", and the track's own name when it has one.
std::string trackWords(const Sequence& s, TrackRef r) {
    const Track* t = trackAt(s, r);
    std::string w = (r.kind == TrackKind::Video ? "V" : "A") + std::to_string(r.index + 1);
    if (t && !t->name.empty() && t->name != w) w += " (" + t->name + ")";
    return w;
}

// Whether a track's clips are seen or heard at all: a muted track's are not, nor an audio track's while another is
// soloed. A track both soloed and muted stays silent, as the mixer keeps it.
bool trackPlays(const Sequence& s, TrackRef r) {
    const Track* t = trackAt(s, r);
    if (!t) return false;
    if (r.kind == TrackKind::Video) return !t->muted;
    const bool anySolo = std::any_of(s.audioTracks.begin(), s.audioTracks.end(), [](const Track& k) { return k.solo; });
    return !t->muted && (!anySolo || t->solo);
}

bool overlapsRange(const Track& t, FrameTime a, FrameTime b) {
    return std::any_of(t.clips.begin(), t.clips.end(), [&](const Clip& c) { return c.start < b && c.end() > a; });
}

// Two audio tracks whose sound may be summed before their mix instead of after it: the same pan, output, automation
// and no inserts or sends on either (a fader's level alone may differ: it is carried into the nested sequence).
bool mixedAlike(const Track& x, const Track& y) {
    return x.effects.empty() && y.effects.empty() && x.sends.empty() && y.sends.empty() && x.pan == y.pan && x.output == y.output &&
           x.surround == y.surround && x.volumeAuto == y.volumeAuto && x.panAuto == y.panAuto && x.volumeTrim == y.volumeTrim &&
           x.surroundXAuto == y.surroundXAuto && x.surroundYAuto == y.surroundYAuto && x.surroundZAuto == y.surroundZAuto &&
           x.muteAuto == y.muteAuto && x.automation == y.automation;
}

// An audio track whose mix changes nothing: no inserts or sends, its fader and trim at 0 dB, centred, no automation, in
// no folder with a fader of its own, feeding `output`.
bool mixesNothing(const Sequence& s, const Track& t, Id output) {
    return t.effects.empty() && t.sends.empty() && t.volumeDb == 0 && t.pan == 0 && t.surround == SurroundPan{} && !t.volumeAuto.varies() &&
           !t.panAuto.varies() && !t.volumeTrim.varies() && t.volumeTrim.value == 0 && !t.muteAuto.varies() && !t.surroundXAuto.varies() &&
           !t.surroundYAuto.varies() && !t.surroundZAuto.varies() && t.output == output && folderGain(s, TrackKind::Audio, t.folder) == 0;
}
}  // namespace

namespace {
// The tracks among `given` taking part in nesting [lo, hi) (unlocked, seen or heard, with clips there), and that range
// widened to take in whole each transition across either end, on every track taking part (found again as it grows).
// Stops at a range starting before the sequence (lo < 0).
std::vector<TrackRef> nestBounds(const Sequence& s, const std::vector<TrackRef>& given, FrameTime& lo, FrameTime& hi) {
    auto takingPart = [&] {
        std::vector<TrackRef> out;
        for (TrackRef r : given) {
            const Track* t = trackAt(s, r);
            if (!editable(t) || !trackPlays(s, r) || std::find(out.begin(), out.end(), r) != out.end()) continue;
            if (overlapsRange(*t, lo, hi)) out.push_back(r);
        }
        return out;
    };
    std::vector<TrackRef> tracks = takingPart();
    for (bool grew = !tracks.empty(); grew;) {
        grew = false;
        for (TrackRef r : tracks) {
            const Track& t = *trackAt(s, r);
            for (const Transition& tr : t.transitions) {
                FrameTime from = 0, to = 0;
                if (!transitionRange(t, tr, from, to)) continue;
                if (from < lo && to > lo) lo = from, grew = true;
                if (from < hi && to > hi) hi = to, grew = true;
            }
        }
        if (lo < 0) break;
        if (grew) tracks = takingPart();
    }
    return tracks;
}
}  // namespace

std::vector<TrackRef> nestRangeStays(const Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& given) {
    std::vector<TrackRef> stays;
    // (over the range nestRange nests: In to Out, widened by the transitions across either)
    b = std::min(b, s.duration());
    if (b <= a) return stays;
    FrameTime lo = a, hi = b;
    nestBounds(s, given, lo, hi);
    for (TrackRef r : given) {
        const Track* t = trackAt(s, r);
        if (!t || !t->locked || std::find(stays.begin(), stays.end(), r) != stays.end()) continue;
        if (overlapsRange(*t, lo, hi)) stays.push_back(r);
    }
    return stays;
}

Result nestRange(Project& p, Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& given, const std::string& name) {
    if (b <= a) return Result::fail("Set In and Out points first");
    // (an Out past the sequence's end: the compound ends where the sequence did, not after it)
    b = std::min(b, s.duration());
    if (b <= a) return Result::fail("Nothing between In and Out to nest");
    // The tracks taking part: unlocked, and seen or heard (a muted track's clips, or those silenced by another track's
    // solo, would be seen or heard once inside the compound: they stay where they are, as a locked track's do), with
    // clips over [lo, hi).
    // Everything that would change the picture or the sound is kept, or refused before anything is cut.
    // A transition across In or Out goes in whole, with the frames on the far side of In or Out that it mixes: the nest
    // starts where the first such transition starts and ends where the last ends, on every track taking part (so what
    // lies over those frames on other tracks keeps its place above or below them). The compound is cut at In and Out
    // after, so its clip between them is the range asked for, with its pieces either side playing on as before.
    FrameTime lo = a, hi = b;
    std::vector<TrackRef> tracks = nestBounds(s, given, lo, hi);
    if (tracks.empty()) return Result::fail("Nothing between In and Out to nest");
    if (lo < 0) return Result::fail("A transition across In starts before the sequence does: move In clear of it");
    // A video track that stays (locked or left out) with a picture in the range between two that go keeps its place:
    // the tracks below it and those above it are nested apart, a compound each, one above the other. The sound goes
    // with the lowest.
    std::vector<std::vector<TrackRef>> bands(1);
    {
        std::vector<int> video;
        for (TrackRef r : tracks)
            if (r.kind == TrackKind::Video) video.push_back(r.index);
        std::sort(video.begin(), video.end());
        for (size_t i = 0; i < video.size(); ++i) {
            if (i > 0)
                for (int k = video[i - 1] + 1; k < video[i]; ++k)
                    if (trackPlays(s, {TrackKind::Video, k}) && overlapsRange(s.videoTracks[size_t(k)], lo, hi)) {
                        bands.emplace_back();
                        break;
                    }
            bands.back().push_back({TrackKind::Video, video[i]});
        }
        for (TrackRef r : tracks)
            if (r.kind == TrackKind::Audio) bands.front().push_back(r);
    }
    // Sound: the compound plays through one audio track's mix. One track's sound stays as it was. Several mixed alike
    // are summed first and played through the lowest one's mix, their faders' (and folders' faders') differences going
    // with each track into the nested sequence. Several mixed apart each take their own track's mix (fader, pan, inserts
    // and automation) into the nested sequence, and the compound's sound goes on a track whose mix changes nothing: one
    // of theirs, another free over the range, or a new one.
    NestAudio sound;
    bool newSoundTrack = false;
    {
        std::vector<int> audio;
        for (TrackRef r : tracks)
            if (r.kind == TrackKind::Audio) audio.push_back(r.index);
        std::sort(audio.begin(), audio.end());
        if (audio.size() > 1) {
            const Track& h = s.audioTracks[size_t(audio[0])];
            auto level = [&](const Track& t) { return trackVolumeAt(t, double(a)) + folderGain(s, TrackKind::Audio, t.folder); };
            const bool alike = std::all_of(audio.begin() + 1, audio.end(), [&](int i) { return mixedAlike(h, s.audioTracks[size_t(i)]); });
            if (alike) {
                // (alike in automation, so by the same amount at every frame)
                for (size_t k = 1; k < audio.size(); ++k)
                    if (const double more = level(s.audioTracks[size_t(audio[k])]) - level(h); more != 0) sound.faderDb[audio[k]] = more;
            } else {
                for (int i : audio) {
                    const Track& t = s.audioTracks[size_t(i)];
                    const std::string words = trackWords(s, {TrackKind::Audio, i});
                    if (s.audioLayout != "stereo")
                        return Result::fail(trackWords(s, {TrackKind::Audio, audio[0]}) + " and " + words +
                                            " are mixed differently (pan, inserts, sends, output or automation): in a surround mix, as one clip "
                                            "they would not sound as they do. Nest them one track at a time");
                    if (!t.sends.empty())
                        return Result::fail(words + " sends to a bus and is mixed differently from the other tracks: as one clip it would not "
                                            "sound as it does. Nest it on its own");
                    if (t.output != h.output)
                        return Result::fail(trackWords(s, {TrackKind::Audio, audio[0]}) + " and " + words +
                                            " feed different buses: as one clip they would not sound as they do. Nest them one track at a time");
                }
                for (int i : audio) {
                    Track settings = s.audioTracks[size_t(i)];
                    settings.clips.clear(), settings.transitions.clear(), settings.lanes.clear(), settings.versions.clear();
                    sound.carry.emplace(i, std::move(settings));
                }
                for (int i : audio)
                    if (mixesNothing(s, s.audioTracks[size_t(i)], h.output)) {
                        sound.target = i;
                        break;
                    }
                for (size_t i = 0; sound.target < 0 && i < s.audioTracks.size(); ++i) {
                    const TrackRef r{TrackKind::Audio, int(i)};
                    const Track& t = s.audioTracks[i];
                    if (std::find(tracks.begin(), tracks.end(), r) == tracks.end() && editable(&t) && trackPlays(s, r) &&
                        !overlapsRange(t, lo, hi) && mixesNothing(s, t, h.output))
                        sound.target = int(i);
                }
                newSoundTrack = sound.target < 0;
            }
        }
    }
    if (newSoundTrack) {
        // (fed where the nested tracks were, and soloed when another track's solo silences the rest, as theirs were)
        const Id output = s.audioTracks[size_t(sound.carry.begin()->first)].output;
        const bool anySolo = std::any_of(s.audioTracks.begin(), s.audioTracks.end(), [](const Track& t) { return t.solo; });
        const TrackRef added = addTrack(p, s, TrackKind::Audio);
        Track& t = *trackAt(s, added);
        t.output = output;
        t.solo = anySolo;
        sound.target = added.index;
    }
    // Cut at lo and hi on each track taking part; the pieces between get link groups of their own (so the clips
    // left outside are not pulled in with them).
    // The pieces after hi get theirs too, so they are not linked to those before lo across the compound.
    std::map<Id, Id> regroup, regroupTail;
    std::vector<std::vector<Id>> inside(bands.size());
    for (size_t band = 0; band < bands.size(); ++band)
        for (TrackRef r : bands[band]) {
            Track* t = trackAt(s, r);
            for (FrameTime at : {lo, hi})
                for (size_t i = 0; i < t->clips.size(); ++i)
                    if (t->clips[i].start < at && t->clips[i].end() > at) {
                        const Id group = t->clips[i].linkGroup;
                        const Id right = splitClip(p, *t, i, at);
                        if (at == hi && group) {
                            auto it = regroupTail.find(group);
                            if (it == regroupTail.end()) it = regroupTail.emplace(group, p.newId()).first;
                            for (Clip& c : t->clips)
                                if (c.id == right) c.linkGroup = it->second;
                        }
                        break;
                    }
            normalize(*t);
            for (Clip& c : t->clips) {
                if (c.start < lo || c.end() > hi) continue;
                if (c.linkGroup) {
                    auto it = regroup.find(c.linkGroup);
                    if (it == regroup.end()) it = regroup.emplace(c.linkGroup, p.newId()).first;
                    c.linkGroup = it->second;
                }
                inside[band].push_back(c.id);
            }
        }
    const Id outerId = s.id;  // (`s` lives in p.sequences, which each nest appends to)
    Result out;
    std::vector<Id> pieces;
    int made = 0;
    for (size_t band = 0; band < bands.size(); ++band) {
        if (inside[band].empty()) continue;
        Sequence& now = *p.findSequence(outerId);
        const std::string bandName = made == 0 ? name : name + " " + std::to_string(made + 1);
        Result placed = nestClips(p, now, inside[band], bandName, lo, hi, true, made == 0 ? &sound : nullptr);
        if (!placed.ok) return placed;
        ++made;
        // The compound cut at In and Out where it starts before or ends after them: its clip between them first, linked
        // to its sound there; the pieces either side linked to each other's.
        Sequence& sq = *p.findSequence(outerId);
        std::vector<Id> body, ends;
        Id headGroup = 0, tailGroup = 0;
        for (Id id : placed.created) {
            Id mid = id;
            for (const FrameTime at : {a, b}) {
                const auto loc = locate(sq, mid);
                if (!loc) break;
                Track& t = *trackAt(sq, loc->track);
                const Clip& c = t.clips[loc->index];
                if (c.start >= at || c.end() <= at) continue;
                const bool linked = c.linkGroup != 0;
                const Id right = splitClip(p, t, loc->index, at);
                if (!right) continue;
                if (at == a) {
                    if (linked) clipById(sq, mid)->linkGroup = headGroup ? headGroup : (headGroup = p.newId());
                    ends.push_back(mid);
                    mid = right;
                } else {
                    if (linked) clipById(sq, right)->linkGroup = tailGroup ? tailGroup : (tailGroup = p.newId());
                    ends.push_back(right);
                }
            }
            body.push_back(mid);
        }
        out.created.insert(out.created.end(), body.begin(), body.end());
        pieces.insert(pieces.end(), ends.begin(), ends.end());
    }
    if (!made) return Result::fail("Nothing between In and Out to nest");
    if (made > 1) {
        // Compounds either side of a track left out move together: their clips between In and Out are one link group,
        // and so are their pieces before In and their pieces after Out.
        Sequence& sq = *p.findSequence(outerId);
        auto link = [&](const std::vector<Id>& ids) {
            Id group = 0;
            for (Id id : ids)
                if (const Clip* c = clipById(sq, id); c && c->linkGroup) group = group ? group : c->linkGroup;
            if (!group) group = p.newId();
            for (Id id : ids)
                if (Clip* c = clipById(sq, id)) c->linkGroup = group;
        };
        std::vector<Id> before, after;
        for (Id id : pieces)
            if (const Clip* c = clipById(sq, id)) (c->start < a ? before : after).push_back(id);
        link(out.created);
        if (!before.empty()) link(before);
        if (!after.empty()) link(after);
    }
    out.created.insert(out.created.end(), pieces.begin(), pieces.end());
    return out;
}

// ---- Duplicate frames -------------------------------------------------------------

std::map<Id, std::vector<DuplicateSpan>> duplicateFrames(const Sequence& s) {
    struct Use {
        const Clip* clip;
        double a, b;  // source frames shown, [a, b)
    };
    std::map<Id, std::vector<Use>> byMedia;
    std::vector<Id> order;  // media in order of first use, for stable groups
    for (const Track& t : s.videoTracks)
        for (const Clip& c : t.clips) {
            if (!c.mediaId || c.isGenerator()) continue;
            const double x = c.sourceAt(0), y = c.sourceAt(double(c.duration));
            if (!std::isfinite(x) || !std::isfinite(y)) continue;
            if (!byMedia.count(c.mediaId)) order.push_back(c.mediaId);
            byMedia[c.mediaId].push_back({&c, std::min(x, y), std::max(x, y)});
        }
    std::map<Id, std::vector<DuplicateSpan>> out;
    for (size_t g = 0; g < order.size(); ++g) {
        // By where they begin in the file, so that each is compared only with those near enough to share a frame.
        std::vector<Use>& uses = byMedia[order[g]];
        std::sort(uses.begin(), uses.end(), [](const Use& x, const Use& y) { return x.a < y.a; });
        double longest = 0;
        for (const Use& u : uses) longest = std::max(longest, u.b - u.a);
        for (size_t i = 0; i < uses.size(); ++i)
            for (size_t j = size_t(std::partition_point(uses.begin(), uses.end(), [&](const Use& u) { return u.a < uses[i].a - longest; }) - uses.begin());
                 j < uses.size() && uses[j].a < uses[i].b; ++j) {
                if (i == j) continue;
                const double lo = std::max(uses[i].a, uses[j].a), hi = std::min(uses[i].b, uses[j].b);
                if (hi - lo < 0.5) continue;  // less than a frame in common
                // The shared source frames back on clip i's timeline.
                const Clip& c = *uses[i].clip;
                const double l0 = c.localForSource(lo), l1 = c.localForSource(hi);
                FrameTime from = c.start + wholeNumber(std::floor(std::min(l0, l1) + 1e-6));
                FrameTime to = c.start + wholeNumber(std::ceil(std::max(l0, l1) - 1e-6));
                from = std::clamp(from, c.start, c.end());
                to = std::clamp(to, c.start, c.end());
                if (to > from) out[c.id].push_back({from, to, int(g)});
            }
    }
    for (auto& [id, spans] : out) {  // merged, in order
        std::sort(spans.begin(), spans.end(), [](const DuplicateSpan& a, const DuplicateSpan& b) { return a.from < b.from; });
        std::vector<DuplicateSpan> merged;
        for (const DuplicateSpan& d : spans) {
            if (!merged.empty() && d.from <= merged.back().to) merged.back().to = std::max(merged.back().to, d.to);
            else merged.push_back(d);
        }
        spans = std::move(merged);
    }
    return out;
}

// ---- Video layouts ------------------------------------------------------------------------

std::vector<Cell> layoutCells(Layout layout, int n, int width, int height, const LayoutOptions& o) {
    const double W = width, H = height, g = std::max(0.0, o.gap);
    auto grid = [&](int cols, int rows) {
        std::vector<Cell> out;
        const double cw = (W - g * (cols + 1)) / cols, ch = (H - g * (rows + 1)) / rows;
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) out.push_back({g + c * (cw + g), g + r * (ch + g), cw, ch});
        return out;
    };
    switch (layout) {
        case Layout::FullFrame: return std::vector<Cell>(size_t(std::max(1, n)), Cell{0, 0, W, H});
        case Layout::SideBySide: return grid(2, 1);
        case Layout::TopAndBottom: return grid(1, 2);
        case Layout::ThreeAcross: return grid(3, 1);
        case Layout::Grid: return grid(2, 2);
        case Layout::PictureInPicture: {
            std::vector<Cell> out{{0, 0, W, H}};
            const double margin = std::max(g, 0.04 * std::min(W, H)), w = std::clamp(o.pipSize, 0.05, 1.0) * W;
            // From the chosen corner, round the others: bottom right, bottom left, top right, top left.
            static constexpr int kOrder[4] = {3, 2, 1, 0};
            const int first = int(std::find(kOrder, kOrder + 4, std::clamp(o.corner, 0, 3)) - kOrder);
            for (int i = 1; i < std::max(2, n); ++i) {
                const int corner = kOrder[(first + i - 1) % 4];
                // Height comes from the clip; the corner is kept by its edge, so y here marks top or bottom.
                out.push_back({corner % 2 ? W - margin - w : margin, corner < 2 ? margin : H - margin, w, 0});
            }
            return out;
        }
    }
    return {};
}

Result arrangeLayout(const Project& p, Sequence& s, const std::vector<Id>& clips, Layout layout, const LayoutOptions& o) {
    // The video clips, from the lowest track up.
    struct Item {
        Clip* clip;
        int track;
    };
    std::vector<Item> items;
    for (Id id : clips)
        if (auto loc = locate(s, id); loc && loc->track.kind == TrackKind::Video)
            if (Clip* c = clipById(s, id); c && std::none_of(items.begin(), items.end(), [c](const Item& it) { return it.clip == c; }))
                items.push_back({c, loc->track.index});
    if (items.empty()) return Result::fail("Select the video clips to arrange");
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.track != b.track ? a.track < b.track : a.clip->start < b.clip->start;
    });
    const double W = s.width, H = s.height;
    const std::vector<Cell> cells = layoutCells(layout, int(items.size()), s.width, s.height, o);
    for (size_t i = 0; i < items.size(); ++i) {
        Clip& c = *items[i].clip;
        // The picture's own size, as the compositor sees it.
        double mw = W, mh = H;
        if (!c.isGenerator())
            if (const MediaItem* m = p.findMedia(c.mediaId)) {
                if (m->kind == MediaKind::Sequence) {
                    if (const Sequence* n = p.findSequence(m->sequenceId)) mw = n->width, mh = n->height;
                } else if (m->width > 0 && m->height > 0) {
                    mw = m->width, mh = m->height;
                }
            }
        const double fit = [&] {
            switch (wholeInt(c.motion.p("fit", 0, 0))) {
                case 1: return std::max(W / mw, H / mh);
                case 2: return W / mw;  // Stretch: the width's factor (the height follows its own)
                case 3: return 1.0;
                default: return std::min(W / mw, H / mh);
            }
        }();
        const double fitY = wholeInt(c.motion.p("fit", 0, 0)) == 2 ? H / mh : fit;
        // Cells past the layout's count share the last one; picture in picture gives each corner the clip's shape.
        Cell cell = cells[std::min(i, cells.size() - 1)];
        double scale, cropX = 0, cropY = 0;
        const double bw = mw * fit, bh = mh * fitY;  // its size at 100 %
        if (layout == Layout::PictureInPicture && i > 0) {
            scale = cell.w / bw;
            cell.h = bh * scale;
            if (cell.y >= H / 2) cell.y -= cell.h;  // a bottom corner: up from the margin
        } else if (layout == Layout::FullFrame) {
            scale = 1;
        } else {
            scale = std::max(cell.w / bw, cell.h / bh);  // cover the cell, then crop the overflow
            cropX = std::max(0.0, (bw * scale - cell.w) / 2 / (bw * scale));
            cropY = std::max(0.0, (bh * scale - cell.h) / 2 / (bh * scale));
        }
        auto set = [&](const char* k, double v) {
            Param& prm = c.motion.params[k];
            prm.keys.clear();
            prm.value = v;
        };
        set("scale", scale * 100);
        set("scale_x", 100);
        set("scale_y", 100);
        set("anchor_x", 0);
        set("anchor_y", 0);
        set("pos_x", layout == Layout::FullFrame ? 0 : cell.x + cell.w / 2 - W / 2);
        set("pos_y", layout == Layout::FullFrame ? 0 : cell.y + cell.h / 2 - H / 2);
        set("crop_left", cropX * 100);
        set("crop_right", cropX * 100);
        set("crop_top", cropY * 100);
        set("crop_bottom", cropY * 100);
    }
    return {};
}

// ---- Close Up -------------------------------------------------------------------------

Result closeUp(Project& p, Sequence& s, Id clipId, FrameTime from, FrameTime to, double zoom, double u, double v) {
    const auto loc = locate(s, clipId);
    if (!loc || loc->track.kind != TrackKind::Video) return Result::fail("Choose a video clip for the close-up");
    const Clip src = s.videoTracks[size_t(loc->track.index)].clips[loc->index];
    const MediaItem* m = p.findMedia(src.mediaId);
    if (!m || src.isGenerator() || m->width <= 0 || m->height <= 0) return Result::fail("A close-up needs a picture from a file");
    from = std::max(from, src.start);
    to = std::min(to, src.end());
    if (to <= from) return Result::fail("The close-up must be within the clip");
    zoom = std::clamp(zoom, 1.05, 4.0);
    Clip c = subClip(src, from, to);
    c.id = p.newId();
    freshClipIds(p, c);
    c.linkGroup = 0;
    c.name = src.name + " (Close Up)";
    // Its framing, at the clip's own scale times `zoom`, keyed nowhere: a fixed punch-in.
    const double fit = [&] {
        switch (wholeInt(src.motion.p("fit", 0, 0))) {
            case 1: return std::max(double(s.width) / m->width, double(s.height) / m->height);
            case 2: return double(s.width) / m->width;
            default: return std::min(double(s.width) / m->width, double(s.height) / m->height);
        }
    }();
    const double scale = src.motion.p("scale", 0, 100) * zoom;
    const double w = m->width * fit * scale / 100.0, h = m->height * fit * scale / 100.0;
    double px = -(std::clamp(u, 0.0, 1.0) - 0.5) * w, py = -(std::clamp(v, 0.0, 1.0) - 0.45) * h;
    // Keep the picture over the whole frame where it is big enough to.
    if (w >= s.width) px = std::clamp(px, -(w - s.width) / 2, (w - s.width) / 2);
    if (h >= s.height) py = std::clamp(py, -(h - s.height) / 2, (h - s.height) / 2);
    for (const char* k : {"scale", "pos_x", "pos_y"}) c.motion.params[k].keys.clear();
    c.motion.params["scale"] = Param(scale);
    c.motion.params["pos_x"] = Param(px);
    c.motion.params["pos_y"] = Param(py);
    // On the track above, a new one if it is the top track or that stretch is taken.
    int above = loc->track.index + 1;
    if (above >= int(s.videoTracks.size()) || !trackEmpty(s.videoTracks[size_t(above)], from, to)) {
        addTrack(p, s, TrackKind::Video);
        above = int(s.videoTracks.size()) - 1;
        if (!trackEmpty(s.videoTracks[size_t(above)], from, to)) return Result::fail("No room above the clip");
    }
    c.start = from;
    Result r = overwrite(p, s, {TrackKind::Video, above}, c);
    if (r.ok && r.created.empty()) r.created.push_back(c.id);
    return r;
}

// ---- Track folders ------------------------------------------------------------------

namespace {
std::string folderKey(TrackKind kind, const std::string& folder) { return (kind == TrackKind::Video ? "V/" : "A/") + folder; }
}  // namespace

Result setTrackFolder(Sequence& s, const std::vector<TrackRef>& tracks, const std::string& folder) {
    if (tracks.empty()) return Result::fail("No tracks");
    if (folder.find('/') != std::string::npos) return Result::fail("Folder names cannot have a slash");
    for (TrackRef r : tracks)
        if (!trackAt(s, r)) return Result::fail("No such track");
    for (TrackRef r : tracks) {
        Track* t = trackAt(s, r);
        if (t->folder == folder) continue;
        const Id before = trackGroupOf(s, *t);
        t->folder = folder;
        t->outOfGroup = false;  // (taken out of its old folder's group; its new folder's group takes it)
        if (trackGroupOf(s, *t) != before) t->groupSwitches.clear();  // (its own settings were for the group it left)
    }
    // Forget the settings of folders that no longer have tracks.
    auto gone = [&](const std::string& key) {
        const TrackKind kind = key.rfind("V/", 0) == 0 ? TrackKind::Video : TrackKind::Audio;
        return folderTracks(s, kind, key.substr(2)).empty();
    };
    std::erase_if(s.collapsedFolders, gone);
    std::erase_if(s.folderGains, [&](const auto& kv) { return gone(kv.first); });
    for (TrackGroup& g : s.trackGroups) std::erase_if(g.folders, gone);  // (and their place in track groups)
    return {};
}

std::vector<int> folderTracks(const Sequence& s, TrackKind kind, const std::string& folder) {
    std::vector<int> out;
    if (folder.empty()) return out;
    const auto& tracks = kind == TrackKind::Video ? s.videoTracks : s.audioTracks;
    for (size_t i = 0; i < tracks.size(); ++i)
        if (tracks[i].folder == folder) out.push_back(int(i));
    return out;
}

bool folderCollapsed(const Sequence& s, TrackKind kind, const std::string& folder) {
    const std::string key = folderKey(kind, folder);
    return std::find(s.collapsedFolders.begin(), s.collapsedFolders.end(), key) != s.collapsedFolders.end();
}

void setFolderCollapsed(Sequence& s, TrackKind kind, const std::string& folder, bool collapsed) {
    const std::string key = folderKey(kind, folder);
    std::erase(s.collapsedFolders, key);
    if (collapsed && !folder.empty()) s.collapsedFolders.push_back(key);
}

double folderGain(const Sequence& s, TrackKind kind, const std::string& folder) {
    if (folder.empty()) return 0;
    const auto it = s.folderGains.find(folderKey(kind, folder));
    return it == s.folderGains.end() ? 0.0 : it->second;
}

void setFolderGain(Sequence& s, TrackKind kind, const std::string& folder, double db) {
    if (folder.empty()) return;
    if (std::fabs(db) < 1e-9) s.folderGains.erase(folderKey(kind, folder));
    else s.folderGains[folderKey(kind, folder)] = db;
}

Result removeBus(Sequence& s, Id bus) {
    auto it = std::find_if(s.buses.begin(), s.buses.end(), [bus](const Bus& b) { return b.id == bus; });
    if (it == s.buses.end()) return Result::fail("No such bus");
    s.buses.erase(it);
    for (Track& t : s.audioTracks) {
        if (t.output == bus) t.output = 0;  // back to the master
        std::erase_if(t.sends, [bus](const Send& sd) { return sd.bus == bus; });
    }
    return {};
}

Result setSend(Sequence& s, int audioTrack, Id bus, double levelDb, bool preFader) {
    if (audioTrack < 0 || audioTrack >= int(s.audioTracks.size())) return Result::fail("No such audio track");
    if (std::none_of(s.buses.begin(), s.buses.end(), [bus](const Bus& b) { return b.id == bus; })) return Result::fail("No such bus");
    Track& t = s.audioTracks[size_t(audioTrack)];
    // A send to the bus the track already feeds would add it there twice.
    if (t.output == bus) return Result::fail("The track already goes to that bus");
    auto it = std::find_if(t.sends.begin(), t.sends.end(), [bus](const Send& sd) { return sd.bus == bus; });
    if (it == t.sends.end()) {
        Send sd;
        sd.bus = bus;
        it = t.sends.insert(t.sends.end(), sd);
    }
    it->levelDb = std::clamp(levelDb, -96.0, 12.0);
    it->preFader = preFader;
    return {};
}

Result removeSend(Sequence& s, int audioTrack, Id bus) {
    if (audioTrack < 0 || audioTrack >= int(s.audioTracks.size())) return Result::fail("No such audio track");
    if (!std::erase_if(s.audioTracks[size_t(audioTrack)].sends, [bus](const Send& sd) { return sd.bus == bus; }))
        return Result::fail("No send to that bus");
    return {};
}

Result renameFolder(Sequence& s, TrackKind kind, const std::string& from, const std::string& to) {
    if (to.empty() || to.find('/') != std::string::npos) return Result::fail("Give the folder a name without a slash");
    if (to != from && !folderTracks(s, kind, to).empty()) return Result::fail("There is already a folder called " + to);
    const std::vector<int> members = folderTracks(s, kind, from);
    if (members.empty()) return Result::fail("No such folder");
    const bool collapsed = folderCollapsed(s, kind, from);
    const double gain = folderGain(s, kind, from);
    for (int i : members) trackAt(s, {kind, i})->folder = to;
    setFolderCollapsed(s, kind, from, false);
    setFolderCollapsed(s, kind, to, collapsed);
    setFolderGain(s, kind, from, 0);
    setFolderGain(s, kind, to, gain);
    // (a track group holding the folder holds it by its new name)
    for (TrackGroup& g : s.trackGroups)
        for (std::string& key : g.folders)
            if (key == folderKey(kind, from)) key = folderKey(kind, to);
    return {};
}

// ---- Through edits -----------------------------------------------------------------

namespace {
bool isThrough(const Track& t, size_t i) {
    if (i + 1 >= t.clips.size()) return false;
    const Clip& a = t.clips[i];
    const Clip& b = t.clips[i + 1];
    if (a.end() != b.start || !a.mediaId || a.mediaId != b.mediaId || a.isGenerator() || b.isGenerator()) return false;
    if (a.speed != b.speed || a.reverse || b.reverse || a.ramped() || b.ramped()) return false;
    if (!a.takes.empty() || !b.takes.empty() || !a.unrendered.empty() || !b.unrendered.empty()) return false;
    if (a.enabled != b.enabled || a.blendMode != b.blendMode || a.angle != b.angle || a.audioAngle != b.audioAngle) return false;
    if (a.effects.size() != b.effects.size()) return false;
    for (size_t k = 0; k < a.effects.size(); ++k)
        if (a.effects[k].type != b.effects[k].type) return false;
    if (std::fabs(b.sourceIn - (a.sourceIn + a.sourceExtent())) > 1e-6 || a.tail != 0 || b.head != 0) return false;
    for (const Transition& tr : t.transitions)
        if (tr.clipA == a.id && tr.clipB == b.id) return false;
    return true;
}

// Merges clip i of the track with the one after it.
void mergeWithNext(Track& t, size_t i) {
    Clip& a = t.clips[i];
    const Clip b = t.clips[i + 1];
    a.duration += b.duration;
    a.tail = b.tail;
    for (const Marker& m : b.markers)
        if (std::find(a.markers.begin(), a.markers.end(), m) == a.markers.end()) a.markers.push_back(m);
    t.clips.erase(t.clips.begin() + long(i) + 1);
    for (Transition& tr : t.transitions)
        if (tr.clipA == b.id) tr.clipA = a.id;
}
}  // namespace

std::vector<Id> throughEdits(const Sequence& s) {
    std::vector<Id> out;
    for (const std::vector<Track>* tracks : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *tracks)
            for (size_t i = 0; i + 1 < t.clips.size(); ++i)
                if (isThrough(t, i)) out.push_back(t.clips[i].id);
    return out;
}

Result joinThroughEdit(Project&, Sequence& s, Id clipId) {
    const auto loc = locate(s, clipId);
    if (!loc) return Result::fail("No such clip");
    Track* t = trackAt(s, loc->track);
    if (t->locked) return Result::fail("The track is locked");
    if (!isThrough(*t, loc->index)) return Result::fail("There is no through edit after that clip");
    const Id next = t->clips[loc->index + 1].id;
    // Linked clips on other tracks that also run through, into the clips linked to the next one.
    std::vector<std::pair<Track*, size_t>> joins{{t, loc->index}};
    const std::vector<Id> after = linkedClips(s, next);
    for (Id x : linkedClips(s, clipId)) {
        if (x == clipId || x == next) continue;
        const auto lx = locate(s, x);
        Track* tx = lx ? trackAt(s, lx->track) : nullptr;
        if (!tx || tx == t || tx->locked || lx->index + 1 >= tx->clips.size()) continue;
        const Id y = tx->clips[lx->index + 1].id;
        if (y != x && std::find(after.begin(), after.end(), y) != after.end() && isThrough(*tx, lx->index)) joins.push_back({tx, lx->index});
    }
    for (auto& [track, index] : joins) mergeWithNext(*track, index);
    return {};
}

int joinThroughEdits(Project& p, Sequence& s, const std::vector<Id>& ids) {
    auto wanted = [&](const Track& t, size_t i) {
        if (ids.empty()) return true;
        return std::find(ids.begin(), ids.end(), t.clips[i].id) != ids.end() ||
               std::find(ids.begin(), ids.end(), t.clips[i + 1].id) != ids.end();
    };
    int joined = 0;
    for (bool again = true; again;) {
        again = false;
        for (std::vector<Track>* tracks : {&s.videoTracks, &s.audioTracks})
            for (Track& t : *tracks)
                for (size_t i = 0; i + 1 < t.clips.size() && !again; ++i)
                    if (!t.locked && isThrough(t, i) && wanted(t, i) && joinThroughEdit(p, s, t.clips[i].id).ok) {
                        ++joined;
                        again = true;  // indices moved: look again
                    }
    }
    return joined;
}

// ---- Auditions -----------------------------------------------------------------

Result addTakes(Project& p, Sequence& s, Id clipId, const std::vector<std::pair<Id, double>>& media) {
    const auto loc = locate(s, clipId);
    Clip* c = clipById(s, clipId);
    if (!loc || !c) return Result::fail("No such clip");
    if (c->isGenerator() || !c->mediaId) return Result::fail("Titles and generators have no takes");
    const bool video = loc->track.kind == TrackKind::Video;
    std::vector<Take> added;
    for (const auto& [id, in] : media) {
        const MediaItem* m = p.findMedia(id);
        if (!m || m->kind == MediaKind::Sequence) return Result::fail("Takes are media files");
        if (video ? !(m->hasVideo || m->kind == MediaKind::Image) : !m->hasAudio)
            return Result::fail(video ? m->name + " has no picture" : m->name + " has no sound");
        // The clip's channel pick, where the take has those channels (another file from the same recorder); else its own sound.
        const int count = sourceChannelCount(*m);
        const bool fits = std::all_of(c->channels.begin(), c->channels.end(), [&](int ch) { return ch < count; });
        added.push_back({id, in - c->sourceIn, m->name, fits ? c->channels : std::vector<int>{}});
    }
    if (added.empty()) return Result::fail("No media to add as takes");
    if (c->takes.empty()) {
        const MediaItem* own = p.findMedia(c->mediaId);
        c->takes.push_back({c->mediaId, 0, c->name.empty() && own ? own->name : c->name, c->channels});
        c->take = 0;
    }
    c->takes.insert(c->takes.end(), added.begin(), added.end());
    return {};
}

Result pickTake(Project& p, Sequence& s, Id clipId, int index, bool linked) {
    Clip* c = clipById(s, clipId);
    if (!c || c->takes.empty()) return Result::fail("That clip is not an audition");
    if (index < 0 || index >= int(c->takes.size())) return Result::fail("No such take");
    if (index == c->take) return {};
    const MediaItem* to = p.findMedia(c->takes[size_t(index)].mediaId);
    if (!to) return Result::fail("That take's media is no longer in the project");
    // Re-based on the new pick: every take's offset from the clip's new in-point.
    const Take next = c->takes[size_t(index)];
    const std::vector<Take> before = c->takes;  // offsets from the clip's in-point before the pick
    const int current = c->take;
    c->takes[size_t(c->take)].name = c->name;  // a rename and a channel choice stay with their take
    c->takes[size_t(c->take)].channels = c->channels;
    for (Take& t : c->takes) t.offset -= next.offset;
    // Linked clips playing one of the takes' media follow when they can play the take as they are: it has what their
    // track plays (a sound-only take leaves the picture as it is) and the channels they pick. One left behind on an
    // earlier take (the picture under a sound-only take) catches up when a take it can play is picked.
    const int count = sourceChannelCount(*to);
    for (Id id : linked ? linkedClips(s, clipId) : std::vector<Id>{}) {
        Clip* l = clipById(s, id);
        if (!l || id == clipId || !l->takes.empty()) continue;
        int on = l->mediaId == before[size_t(current)].mediaId ? current : -1;
        for (int k = 0; on < 0 && k < int(before.size()); ++k)
            if (before[size_t(k)].mediaId == l->mediaId) on = k;
        const auto at = on >= 0 && on != index ? locate(s, id) : std::nullopt;
        if (!at || (at->track.kind == TrackKind::Video ? !(to->hasVideo || to->kind == MediaKind::Image) : !to->hasAudio) ||
            std::any_of(l->channels.begin(), l->channels.end(), [&](int ch) { return ch >= count; }))
            continue;
        l->mediaId = next.mediaId;
        l->sourceIn += next.offset - before[size_t(on)].offset;
    }
    c->mediaId = next.mediaId;
    c->sourceIn += next.offset;
    c->name = next.name;
    c->channels = next.channels;
    c->take = index;
    return {};
}

Result cycleTake(Project& p, Sequence& s, Id clipId, int step) {
    const Clip* c = clipById(s, clipId);
    if (!c || c->takes.empty()) return Result::fail("That clip is not an audition");
    const int n = int(c->takes.size());
    return pickTake(p, s, clipId, ((c->take + step) % n + n) % n);
}

Result finalizeAudition(Project&, Sequence& s, Id clipId) {
    Clip* c = clipById(s, clipId);
    if (!c || c->takes.empty()) return Result::fail("That clip is not an audition");
    c->takes.clear();
    c->take = 0;
    return {};
}

Result placeSoundRange(Project& p, Sequence& s, Id mediaId, FrameTime at, int64_t first, int64_t count, int rate, TrackRef audioTrack,
                       bool insertMode) {
    if (count <= 0 || rate <= 0 || first < 0) return Result::fail("Nothing to place");
    const MediaItem* m = p.findMedia(mediaId);
    if (!m || !m->hasAudio || m->kind == MediaKind::Image) return Result::fail("The media has no sound");
    if (!editable(trackAt(s, audioTrack))) return Result::fail("No unlocked target track for this media");
    // Built here rather than by placeMedia, which ends a clip at the media's last whole frame: a stretch running to
    // the end of its file takes the frame its last samples fall in, the rest of that frame silent.
    const double fps = s.fpsValue();
    const double in = double(first) * fps / rate, length = double(count) * fps / rate;
    const FrameTime frames = std::max<FrameTime>(1, wholeNumber(std::ceil(length - 1e-9)));
    Clip c = makeClip(p, *m, TrackKind::Audio, s);
    c.id = p.newId();
    c.start = std::max<FrameTime>(0, at);
    c.sourceIn = in;
    c.duration = frames;
    c.tail = std::clamp(double(frames) - length, 0.0, 1.0 - 1e-9);
    c.channels = newClipChannels(*m);
    if (insertMode) rippleOpen(p, s, c.start, frames, rippleTracks(s, {audioTrack}));
    Result r = overwrite(p, s, audioTrack, c);
    if (r.ok && (m->audioChannelMode == kChannelsMono || m->audioChannelMode == kChannelsPairs) && sourceChannelCount(*m) > 1) {
        const Result split = splitAudioChannels(p, s, c.id, m->audioChannelMode == kChannelsPairs);
        r.created.insert(r.created.end(), split.created.begin(), split.created.end());
    }
    return r;
}

Result editSoundSamples(const Project& p, Sequence& s, Id clip, SampleEdit what, int64_t samples, int rate) {
    const auto loc = locate(s, clip);
    if (!loc || loc->track.kind != TrackKind::Audio) return Result::fail("Only sound clips can be edited by samples");
    Track* t = trackAt(s, loc->track);
    if (!editable(t)) return Result::fail("The track is locked");
    const Clip c = t->clips[loc->index];
    if (c.ramped()) return Result::fail("A clip with a speed ramp cannot be edited by samples");
    if (rate <= 0) return Result::fail("No sample rate");
    const double fps = s.fpsValue(), d = double(samples) * fps / rate, one = fps / rate;
    double from = soundStart(c), to = soundEnd(c), slip = 0, keyShift = 0;
    switch (what) {
        case SampleEdit::Move: from += d, to += d, keyShift = d; break;
        case SampleEdit::TrimStart: from += d; break;
        case SampleEdit::TrimEnd: to -= d; break;
        case SampleEdit::Slip: slip = d; break;
    }
    if (to - from < one * 0.5) return Result::fail("That leaves no sound");
    if (from < -1e-9) return Result::fail("That would start before the sequence does");
    for (const Transition& tr : t->transitions)
        if (tr.clipA == c.id || tr.clipB == c.id) return Result::fail("Remove its transitions first");
    // What plays at a timeline time, before and after (the content moves with a move, else stays).
    const auto sourceAt = [](const Clip& cl, double time) { return cl.sourceAt(time - double(cl.start)); };
    Clip out = c;
    constexpr double eps = 1e-7;
    out.start = wholeNumber(std::floor(from + eps));
    const FrameTime endCell = wholeNumber(std::ceil(to - eps));
    out.duration = std::max<FrameTime>(1, endCell - out.start);
    out.head = std::clamp(from - double(out.start), 0.0, 0.999999);
    out.tail = std::clamp(double(out.end()) - to, 0.0, 0.999999);
    out.sourceIn = 0;
    out.sourceIn = sourceAt(c, from - keyShift) + slip - sourceAt(out, from);
    if (const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr; m && m->duration > 0) {
        const double a = std::min(sourceAt(out, from), sourceAt(out, to)), b = std::max(sourceAt(out, from), sourceAt(out, to));
        if (a < -one * 0.5 || b > m->duration * fps + one * 0.5) return Result::fail("That runs past the end of its media");
    }
    if (out.start != c.start || out.end() != c.end()) {
        for (size_t i = 0; i < t->clips.size(); ++i)
            if (i != loc->index && t->clips[i].start < out.end() && out.start < t->clips[i].end())
                return Result::fail("There is another clip in the way");
    }
    // Keys stay where they are on the timeline, or move with the sound (to a fraction of a frame); an expression's
    // time keeps counting from where it did. Two keys may not come to share a frame.
    const double shift = keyShift - double(out.start - c.start);
    bool collide = false;
    auto shiftKeys = [&](Effect& e) {
        for (auto& [name, param] : e.params) {
            for (Keyframe& k : param.keys) {
                const double time = k.time() + shift;
                k.t = wholeNumber(std::floor(time + eps));
                k.sub = std::clamp(time - double(k.t), 0.0, 0.999999);
                if (k.sub < eps) k.sub = 0;
            }
            for (size_t i = 1; i < param.keys.size(); ++i) collide = collide || param.keys[i].t == param.keys[i - 1].t;
            if (!param.expr.empty()) param.exprFrom -= out.start - c.start;
        }
    };
    if (shift != 0) {
        shiftKeys(out.audio);
        for (Effect& e : out.effects) shiftKeys(e);
        if (collide) return Result::fail("Two of its keys would fall on one frame");
    }
    t->clips[loc->index] = out;
    normalize(*t);
    return {};
}

}  // namespace montage::edit
