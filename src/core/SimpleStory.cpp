#include "SimpleStory.h"

#include <QString>
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include "Effects.h"
#include "TrackGroups.h"
#include "render/Titles.h"

namespace montage::simple {

namespace {

bool same(double a, double b) { return std::fabs(a - b) < 1e-9; }

const Track* track(const Sequence& s, TrackRef r) { return trackAt(s, r); }

bool isGeneratedGraphic(const Clip& c) { return c.isGenerator(); }

bool nested(const Project& p, const Clip& c) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    return m && m->kind == MediaKind::Sequence;
}

// The clip's own sound: the one clip on A1 linked to it, starting and ending with it.
Id ownSound(const Sequence& s, const Clip& picture) {
    if (!picture.linkGroup) return 0;
    const Track* a1 = track(s, kSoundTrack);
    if (!a1) return 0;
    for (const Clip& c : a1->clips)
        if (c.linkGroup == picture.linkGroup && c.start == picture.start && c.duration == picture.duration) return c.id;
    return 0;
}

// Whether any setting of a fixed attribute or effect differs from its default, apart from `allowed` (which may still
// not be keyed); `keyed` set when a setting has keys or an expression. A shutter angle may also be the sequence's
// (`shutter`), which new transforms take.
bool changed(const Effect& e, const std::set<std::string>& allowed, bool* keyed, double shutter) {
    if (e.empty()) return false;
    const Effect ref = makeEffect(e.type, e.id);
    bool differs = !e.enabled;
    for (const auto& [name, prm] : e.params) {
        if (prm.varies()) {
            *keyed = true;
            continue;
        }
        if (allowed.count(name)) continue;
        const auto it = ref.params.find(name);
        if (name == "shutter" && same(prm.value, shutter)) continue;
        if (!same(prm.value, it == ref.params.end() ? 0.0 : it->second.value)) differs = true;
    }
    for (const auto& [name, value] : e.strings) {
        const auto it = ref.strings.find(name);
        if (value != (it == ref.strings.end() ? std::string() : it->second)) differs = true;
    }
    return differs;
}

Effect lookEffect(const Look& look, Id id) {
    Effect e = makeEffect(look.effect, id);
    for (const auto& [name, value] : look.values) e.params[name].set(0, value);
    return e;
}

bool isLookEffect(const Effect& e) {
    for (const Look& l : looks())
        if (e.type == l.effect && e == lookEffect(l, e.id)) return true;
    return false;
}

// What one clip carries that Simple cannot show (not its transitions).
void clipWork(const Sequence& s, const Clip& c, bool picture, std::vector<std::string>& out) {
    auto add = [&](const char* why) {
        if (std::find(out.begin(), out.end(), why) == out.end()) out.push_back(why);
    };
    bool keyed = false;
    if (!c.effects.empty() && !(picture && c.effects.size() == 1 && isLookEffect(c.effects[0]))) add("effects");
    for (const Effect& e : c.effects)
        for (const auto& [n, prm] : e.params)
            if (prm.varies()) keyed = true;
    if (!c.grade.empty()) add("a colour node graph");
    if (!c.composite.empty()) add("a compositing graph");
    if (!c.gradeVersions.empty()) add("grade versions");
    if (c.colorGroup) add("a colour group");
    if (!c.trims.empty()) add("trim passes");
    if (changed(c.motion, {"fit"}, &keyed, s.shutterAngle) || c.motion.p("fit", 0, 0) > 1.5) add("a transform");
    if (changed(c.audio, {"gain_db"}, &keyed, s.shutterAngle)) add("pan");
    if (changed(c.timing, {"maintain_pitch"}, &keyed, s.shutterAngle)) add("time remapping");
    if (c.isGenerator())
        for (const auto& [n, prm] : c.generator.params)
            if (prm.varies()) keyed = true;
    if (keyed) add("keyframes or an expression");
    if (!same(c.speed, 1) && !same(c.speed, 0.5) && !same(c.speed, 2)) add("a speed change");
    if (c.reverse) add("reverse");
    if (c.blendMode != "normal") add("a blend mode");
    if (!c.enabled) add("turned off");
    if (!c.animIn.type.empty() || !c.animOut.type.empty() || !c.animLoop.type.empty()) add("an animation");
    if (!c.takes.empty()) add("takes");
    if (c.duck) add("Auto Duck");
    if (!c.unrendered.empty()) add("rendered in place");
    if (!c.layer.empty()) add("an EXR layer");
    if (!same(c.head, 0) || !same(c.tail, 0)) add("sound placed between frames");
    if (!c.fields.empty()) add("graphic fields");
}

bool simpleTransition(const Transition& t, TrackKind kind) {
    return kind == TrackKind::Video ? t.type == "cross_dissolve" : t.type == "crossfade";
}

std::vector<Transition> transitionsOf(const Track& t, Id clip) {
    std::vector<Transition> out;
    for (const Transition& tr : t.transitions)
        if (tr.clipA == clip || tr.clipB == clip) out.push_back(tr);
    return out;
}

Track& ensureTrack(Project& p, Sequence& s, TrackRef r) {
    auto& list = r.kind == TrackKind::Video ? s.videoTracks : s.audioTracks;
    while (int(list.size()) <= r.index) edit::addTrack(p, s, r.kind);
    return list[size_t(r.index)];
}

std::optional<edit::ClipLoc> where(const Sequence& s, Id clip) { return edit::locate(s, clip); }

bool onStory(const Sequence& s, Id clip) {
    const auto loc = where(s, clip);
    return loc && loc->track == kStoryTrack;
}

FrameTime second(const Sequence& s) { return FrameTime(std::llround(s.fpsValue())); }

const Transition* findTransition(const Track* t, Id a, Id b) {
    if (!t) return nullptr;
    for (const Transition& tr : t->transitions)
        if (tr.clipA == a && tr.clipB == b) return &tr;
    return nullptr;
}

}  // namespace

// ---- The rows ---------------------------------------------------------------------------------------------------------

Story storyOf(const Project& p, const Sequence& s) {
    Story out;
    auto row = [&](TrackRef r, std::vector<RowClip>& into) {
        const Track* t = track(s, r);
        if (!t) return;
        for (const Clip& c : t->clips) {
            RowClip rc;
            rc.clip = c.id;
            rc.sound = r == kStoryTrack ? ownSound(s, c) : (r.kind == TrackKind::Audio ? c.id : 0);
            rc.start = c.start;
            rc.duration = c.duration;
            rc.fullModeWork = hasFullModeWork(p, s, c.id);
            into.push_back(rc);
        }
    };
    row(kStoryTrack, out.story);
    row(kTitleTrack, out.titles);
    row(kMusicTrack, out.music);
    row(kVoiceTrack, out.voice);
    return out;
}

std::vector<std::string> fullModeWorkOf(const Project& p, const Sequence& s, Id clip) {
    (void)p;
    std::vector<std::string> out;
    const auto loc = where(s, clip);
    if (!loc) return out;
    const Track* t = track(s, loc->track);
    const Clip& c = t->clips[loc->index];
    clipWork(s, c, loc->track.kind == TrackKind::Video, out);
    if (loc->track == kStoryTrack) {
        const Id sound = ownSound(s, c);
        if (const Clip* sc = sound ? edit::clipById(s, sound) : nullptr) clipWork(s, *sc, false, out);
        bool odd = false;
        for (const Transition& tr : transitionsOf(*t, c.id)) odd = odd || !simpleTransition(tr, TrackKind::Video);
        if (const Track* a1 = track(s, kSoundTrack); a1 && sound)
            for (const Transition& tr : transitionsOf(*a1, sound)) odd = odd || !simpleTransition(tr, TrackKind::Audio);
        if (odd) out.push_back("a transition");
    }
    return out;
}

bool hasFullModeWork(const Project& p, const Sequence& s, Id clip) { return !fullModeWorkOf(p, s, clip).empty(); }

std::string tooComplex(const Project& p, const Sequence& s) {
    if (s.multicam) return "It holds a multicam clip's angles.";
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            for (const Clip& c : t.clips)
                if (nested(p, c)) return "It plays nested sequences.";
    for (size_t i = 2; i < s.videoTracks.size(); ++i)
        if (!s.videoTracks[i].clips.empty()) return "It has pictures on more than two tracks.";
    for (size_t i = 3; i < s.audioTracks.size(); ++i)
        if (!s.audioTracks[i].clips.empty()) return "It has sound on more than three tracks.";
    if (const Track* v2 = track(s, kTitleTrack))
        for (const Clip& c : v2->clips)
            if (!isGeneratedGraphic(c)) return "It has pictures laid over other pictures.";
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            if (t.locked) return "A track is locked.";
    // (an edit on a track grouped for editing is made on the others too: a split would cut the music or titles)
    for (TrackRef r : allTracks(s))
        if (groupTracks(s, r, GroupSwitch::Editing).size() > 1) return "Some tracks are grouped for editing.";
    std::set<Id> ownSounds;
    if (const Track* v1 = track(s, kStoryTrack))
        for (const Clip& c : v1->clips) {
            const std::vector<Id> links = c.linkGroup ? edit::linkedClips(s, c.id) : std::vector<Id>{c.id};
            if (links.size() <= 1) continue;
            const Id sound = ownSound(s, c);
            if (!sound || links.size() != 2) return "Some sound is not beside its own picture.";
            ownSounds.insert(sound);
        }
    if (const Track* a1 = track(s, kSoundTrack))
        for (const Clip& c : a1->clips)
            if (!ownSounds.count(c.id)) return "Some sound on the first sound track is not a picture's own.";
    for (TrackRef r : {kTitleTrack, kMusicTrack, kVoiceTrack})
        if (const Track* t = track(s, r))
            for (const Clip& c : t->clips)
                if (c.linkGroup && edit::linkedClips(s, c.id).size() > 1) return "Some clips are linked across rows.";
    return {};
}

Id makeSimpleCopy(Project& p, Id id, int* leftOut) {
    const Sequence* src = p.findSequence(id);
    if (!src) return 0;
    const Id copy = edit::duplicateSequence(p, id, src->name + " (simple copy)");
    Sequence* sp = p.findSequence(copy);
    if (!sp) return 0;
    Sequence& s = *sp;
    int dropped = 0;
    // Every clip as it is in the copy, by track, and the transitions.
    struct Placed {
        Clip clip;
        TrackRef from;
    };
    std::vector<Placed> all;
    std::vector<std::pair<TrackRef, Transition>> transitions;
    for (TrackRef r : allTracks(s)) {
        const Track* t = track(s, r);
        for (const Clip& c : t->clips) all.push_back({c, r});
        for (const Transition& tr : t->transitions) transitions.push_back({r, tr});
    }
    auto findPlaced = [&](Id clip) -> Placed* {
        for (Placed& pl : all)
            if (pl.clip.id == clip) return &pl;
        return nullptr;
    };
    // The new tracks: the copy's own first two picture and three sound tracks (made where it has fewer), emptied.
    auto fresh = [&](TrackKind kind, size_t index) {
        const auto& list = kind == TrackKind::Video ? s.videoTracks : s.audioTracks;
        Track t = index < list.size() ? list[index] : makeTrack(p, kind, (kind == TrackKind::Video ? "V" : "A") + std::to_string(index + 1));
        t.clips.clear();
        t.transitions.clear();
        t.locked = false;
        t.lanes.clear();
        t.versions.clear();
        t.version = 0;
        t.group = 0;
        return t;
    };
    std::vector<Track> video{fresh(TrackKind::Video, 0), fresh(TrackKind::Video, 1)};
    std::vector<Track> audio{fresh(TrackKind::Audio, 0), fresh(TrackKind::Audio, 1), fresh(TrackKind::Audio, 2)};
    std::set<Id> used;
    std::vector<Clip> other;  // sound to place on the music and voice rows
    // The story: V1's pictures, each with its own sound.
    for (Placed& pl : all) {
        if (pl.from != kStoryTrack) continue;
        used.insert(pl.clip.id);
        if (nested(p, pl.clip)) {
            ++dropped;
            if (pl.clip.linkGroup)
                for (Placed& o : all)
                    if (o.clip.linkGroup == pl.clip.linkGroup && !used.count(o.clip.id)) used.insert(o.clip.id), ++dropped;
            continue;
        }
        Clip picture = pl.clip;
        Placed* sound = nullptr;
        if (picture.linkGroup)
            for (Placed& o : all)
                if (o.from.kind == TrackKind::Audio && !used.count(o.clip.id) && o.clip.linkGroup == picture.linkGroup &&
                    o.clip.mediaId == picture.mediaId && o.clip.start == picture.start && o.clip.duration == picture.duration &&
                    !nested(p, o.clip)) {
                    sound = &o;
                    break;
                }
        if (sound) {
            used.insert(sound->clip.id);
            audio[0].clips.push_back(sound->clip);
        } else {
            picture.linkGroup = 0;
        }
        video[0].clips.push_back(picture);
    }
    // Pictures above: graphics to the titles row where they fit; the rest (and their linked sound) left out.
    std::vector<Clip> graphics;
    for (Placed& pl : all) {
        if (pl.from.kind != TrackKind::Video || pl.from == kStoryTrack || used.count(pl.clip.id)) continue;
        used.insert(pl.clip.id);
        if (isGeneratedGraphic(pl.clip)) {
            Clip g = pl.clip;
            g.linkGroup = 0;
            graphics.push_back(g);
            continue;
        }
        ++dropped;
        if (pl.clip.linkGroup)
            for (Placed& o : all)
                if (o.from.kind == TrackKind::Audio && o.clip.linkGroup == pl.clip.linkGroup && !used.count(o.clip.id))
                    used.insert(o.clip.id), ++dropped;
    }
    for (Placed& pl : all) {
        if (pl.from.kind != TrackKind::Audio || used.count(pl.clip.id)) continue;
        used.insert(pl.clip.id);
        if (nested(p, pl.clip)) {
            ++dropped;
            continue;
        }
        Clip c = pl.clip;
        c.linkGroup = 0;
        other.push_back(c);
    }
    auto byStart = [](const Clip& a, const Clip& b) { return a.start < b.start; };
    std::stable_sort(graphics.begin(), graphics.end(), byStart);
    std::stable_sort(other.begin(), other.end(), byStart);
    auto fits = [](const Track& t, const Clip& c) { return edit::trackEmpty(t, c.start, c.end()); };
    for (const Clip& g : graphics) {
        if (fits(video[1], g)) {
            video[1].clips.push_back(g);
            edit::normalize(video[1]);
        } else {
            ++dropped;
        }
    }
    for (const Clip& c : other) {
        Track* to = fits(audio[1], c) ? &audio[1] : fits(audio[2], c) ? &audio[2] : nullptr;
        if (!to) {
            ++dropped;
            continue;
        }
        to->clips.push_back(c);
        edit::normalize(*to);
    }
    // Transitions whose clips all stayed together on one track.
    auto newTrackOf = [&](Id clip) -> Track* {
        for (auto* list : {&video, &audio})
            for (Track& t : *list)
                for (const Clip& c : t.clips)
                    if (c.id == clip) return &t;
        return nullptr;
    };
    for (const auto& [from, tr] : transitions) {
        (void)from;
        Track* a = tr.clipA ? newTrackOf(tr.clipA) : nullptr;
        Track* b = tr.clipB ? newTrackOf(tr.clipB) : nullptr;
        Track* to = tr.clipA && tr.clipB ? (a == b ? a : nullptr) : (a ? a : b);
        if (to) to->transitions.push_back(tr);
    }
    (void)findPlaced;
    s.videoTracks = std::move(video);
    s.audioTracks = std::move(audio);
    for (auto* list : {&s.videoTracks, &s.audioTracks})
        for (Track& t : *list) edit::normalize(t);
    s.trackGroups.clear();
    s.multicam = false;
    p.activeSequence = copy;
    if (leftOut) *leftOut = dropped;
    return copy;
}

// ---- Edits ------------------------------------------------------------------------------------------------------------

edit::Result addToStory(Project& p, Sequence& s, Id media, int index) {
    const MediaItem* m = p.findMedia(media);
    if (!m) return edit::Result::fail("Unknown media");
    if (m->kind == MediaKind::Sequence) return edit::Result::fail("A sequence is added to a cut in Full mode");
    const bool picture = m->hasVideo || m->kind == MediaKind::Image;
    if (!picture) {
        FrameTime end = 0;
        if (const Track* t = track(s, kMusicTrack); t && !t->clips.empty()) end = t->clips.back().end();
        return addMusic(p, s, media, end);
    }
    ensureTrack(p, s, kStoryTrack);
    ensureTrack(p, s, kSoundTrack);
    const Track& v1 = *track(s, kStoryTrack);
    FrameTime at = 0;
    if (index >= 0 && index < int(v1.clips.size())) at = v1.clips[size_t(index)].start;
    else if (!v1.clips.empty()) at = v1.clips.back().end();
    return edit::placeMedia(p, s, media, at, 0, -1, kStoryTrack, kSoundTrack, true);
}

namespace {
edit::Result addSound(Project& p, Sequence& s, Id media, FrameTime at, TrackRef row) {
    const MediaItem* m = p.findMedia(media);
    if (!m) return edit::Result::fail("Unknown media");
    if (!m->hasAudio || m->kind == MediaKind::Image || m->kind == MediaKind::Sequence) return edit::Result::fail("It has no sound to add");
    ensureTrack(p, s, kStoryTrack);
    Track& t = ensureTrack(p, s, row);
    // A music row Simple starts (its track empty) plays under the cut, not sync-locked; a track already holding clips
    // keeps the setting it has, whatever Full mode made it.
    if (row == kMusicTrack && t.clips.empty()) t.syncLock = false;
    return edit::placeMedia(p, s, media, at, 0, -1, kStoryTrack, row, false, false, true);
}
}  // namespace

edit::Result addMusic(Project& p, Sequence& s, Id media, FrameTime at) { return addSound(p, s, media, at, kMusicTrack); }
edit::Result addVoice(Project& p, Sequence& s, Id media, FrameTime at) { return addSound(p, s, media, at, kVoiceTrack); }

edit::Result addTitle(Project& p, Sequence& s, FrameTime at, const std::string& text) {
    ensureTrack(p, s, kTitleTrack);
    Clip c = makeGeneratorClip(p, "title", FrameTime(std::llround(5 * s.fpsValue())));
    c.start = std::max<FrameTime>(0, at);
    if (!text.empty()) c.generator.strings["text"] = text;
    return edit::overwrite(p, s, kTitleTrack, c);
}

namespace {

using Transitions = std::vector<std::pair<TrackRef, Transition>>;

// Every transition of the cut, by track.
Transitions transitionsOf(const Sequence& s) {
    Transitions all;
    for (TrackRef r : allTracks(s))
        for (const Transition& tr : track(s, r)->transitions) all.push_back({r, tr});
    return all;
}

// After swaps (each keeps only the swapped pair's transition, as Full mode's Swap does), those they dropped come back
// where their clips still meet in the same order (or, for a fade, where its edge still meets nothing) and the edit has
// none: a move of more than one place keeps the transitions between clips that are still next to each other, of
// whatever type, picture and sound.
void keepTransitions(Sequence& s, const Transitions& before) {
    std::set<TrackRef> changed;
    for (const auto& [r, tr] : before) {
        Track* t = trackAt(s, r);
        if (!t || std::any_of(t->transitions.begin(), t->transitions.end(), [&](const Transition& o) { return o.id == tr.id; })) continue;
        const Clip* a = nullptr;
        const Clip* b = nullptr;
        for (const Clip& c : t->clips) {
            if (tr.clipA && c.id == tr.clipA) a = &c;
            if (tr.clipB && c.id == tr.clipB) b = &c;
        }
        if ((tr.clipA && !a) || (tr.clipB && !b) || (!a && !b)) continue;
        bool fits = a && b ? a->end() == b->start : true;
        for (const Clip& c : t->clips) {
            if (!b && c.start == a->end()) fits = false;  // (a fade out whose clip now meets the next)
            if (!a && c.id != b->id && c.end() == b->start) fits = false;
        }
        for (const Transition& o : t->transitions)
            if ((tr.clipA && o.clipA == tr.clipA) || (tr.clipB && o.clipB == tr.clipB)) fits = false;
        if (!fits) continue;
        t->transitions.push_back(tr);
        changed.insert(r);
    }
    // (in the order they had)
    auto order = [&](TrackRef r, Id id) {
        for (size_t k = 0; k < before.size(); ++k)
            if (before[k].first == r && before[k].second.id == id) return k;
        return before.size();
    };
    for (TrackRef r : changed) {
        Track& t = *trackAt(s, r);
        std::stable_sort(t.transitions.begin(), t.transitions.end(),
                         [&](const Transition& x, const Transition& y) { return order(r, x.id) < order(r, y.id); });
        edit::normalize(t);
    }
}

}  // namespace

edit::Result moveInStory(Project& p, Sequence& s, Id clip, int index) {
    auto loc = where(s, clip);
    if (!loc || loc->track != kStoryTrack) return edit::Result::fail("Not a clip of the story");
    const int n = int(track(s, kStoryTrack)->clips.size());
    index = std::clamp(index, 0, n - 1);
    int at = int(loc->index);
    if (at == index) return edit::Result::fail({});
    const Transitions before = transitionsOf(s);
    while (at != index) {
        const bool later = at < index;
        edit::Result r = edit::swapClip(p, s, clip, later);
        if (!r.ok) return r;
        at += later ? 1 : -1;
    }
    keepTransitions(s, before);
    return {};
}

edit::Result swapOnRow(Project& p, Sequence& s, Id clip, Id other) {
    if (clip == other) return edit::Result::fail({});
    const auto a = where(s, clip), b = where(s, other);
    if (!a || !b || a->track != b->track) return edit::Result::fail("Not two clips of one row");
    if (a->track == kStoryTrack) return edit::Result::fail("Story clips are moved by their place in the story");
    if (a->track != kTitleTrack && a->track != kMusicTrack && a->track != kVoiceTrack) return edit::Result::fail("Not a clip of a row");
    // The earlier one passes every clip up to the later one's place, then the later one goes back to the earlier one's:
    // the two change places and those between keep their order.
    const bool clipFirst = a->index < b->index;
    const Id first = clipFirst ? clip : other, second = clipFirst ? other : clip;
    const int i = int(std::min(a->index, b->index)), j = int(std::max(a->index, b->index));
    const Transitions before = transitionsOf(s);
    for (int k = i; k < j; ++k)
        if (edit::Result r = edit::swapClip(p, s, first, true); !r.ok) return r;
    for (int k = j - 1; k > i; --k)
        if (edit::Result r = edit::swapClip(p, s, second, false); !r.ok) return r;
    keepTransitions(s, before);
    return {};
}

edit::Result trimClip(Project& p, Sequence& s, Id clip, edit::Edge edge, FrameTime delta) {
    if (delta == 0) return edit::Result::fail({});
    const bool story = onStory(s, clip);
    return edit::trim(p, s, clip, edge, delta, story ? edit::TrimMode::Ripple : edit::TrimMode::Normal, true);
}

edit::Result splitAt(Project& p, Sequence& s, FrameTime frame) { return edit::razorTogether(p, s, {kStoryTrack}, frame); }

edit::Result removeClip(Project& p, Sequence& s, Id clip) {
    if (!where(s, clip)) return edit::Result::fail("No such clip");
    return edit::removeClips(p, s, edit::expandLinks(s, {clip}), onStory(s, clip));
}

edit::Result moveOnRow(Project& p, Sequence& s, Id clip, FrameTime delta) {
    if (delta == 0) return edit::Result::fail({});
    if (onStory(s, clip)) return edit::Result::fail("Story clips are moved by their place in the story");
    return edit::moveClips(p, s, {clip}, delta, 0, 0, false);
}

// ---- Settings ---------------------------------------------------------------------------------------------------------

Id soundOf(const Sequence& s, Id clip) {
    const auto loc = where(s, clip);
    if (!loc) return 0;
    const Clip& c = track(s, loc->track)->clips[loc->index];
    if (loc->track.kind == TrackKind::Audio) return c.id;
    return loc->track == kStoryTrack ? ownSound(s, c) : 0;
}

edit::Result setVolume(Project& p, Sequence& s, Id clip, double db) {
    Clip* c = edit::clipById(s, soundOf(s, clip));
    if (!c) return edit::Result::fail("It has no sound");
    if (c->audio.empty()) c->audio = makeEffect(p, "volume");
    Param& gain = c->audio.params["gain_db"];
    if (gain.varies()) return edit::Result::fail("Its volume changes over time: set it in Full mode");
    if (same(gain.value, db)) return edit::Result::fail({});
    gain.set(0, db);
    return {};
}

double volumeOf(const Sequence& s, Id clip) {
    const Clip* c = edit::clipById(s, soundOf(s, clip));
    return c ? c->audio.p("gain_db", 0, 0) : 0;
}

edit::Result setSpeed(Project& p, Sequence& s, Id clip, double speed) {
    const Clip* c = edit::clipById(s, clip);
    if (!c) return edit::Result::fail("No such clip");
    if (c->ramped() || c->reverse) return edit::Result::fail("Its speed was set in Full mode");
    // (the speed it has already: no edit, and its Maintain Pitch left as it is)
    if (same(c->speed, speed)) return edit::Result::fail({});
    const bool reverse = c->reverse;
    edit::setMaintainPitch(p, s, clip, true);
    return edit::setSpeed(p, s, clip, speed, true, reverse);
}

edit::Result setFill(Project& p, Sequence& s, Id clip, bool fill) {
    Clip* c = edit::clipById(s, clip);
    if (!c) return edit::Result::fail("No such clip");
    if (!fitShown(s, clip)) return edit::Result::fail("Its picture size was set in Full mode");
    if (c->motion.empty()) c->motion = makeEffect(p, "transform");
    Param& fit = c->motion.params["fit"];
    if (same(fit.value, fill ? 1 : 0)) return edit::Result::fail({});
    fit.set(0, fill ? 1 : 0);
    return {};
}

bool fitShown(const Sequence& s, Id clip) {
    const Clip* c = edit::clipById(s, clip);
    if (!c) return false;
    const auto it = c->motion.params.find("fit");
    if (it == c->motion.params.end()) return true;
    return !it->second.varies() && (same(it->second.value, 0) || same(it->second.value, 1));
}

bool fillOf(const Sequence& s, Id clip) {
    const Clip* c = edit::clipById(s, clip);
    return c && std::lround(c->motion.p("fit", 0, 0)) == 1;
}

edit::Result setText(Project& p, Sequence& s, Id clip, const std::string& text) {
    (void)p;
    Clip* c = edit::clipById(s, clip);
    if (!c || c->generator.type != "title") return edit::Result::fail("Not a title");
    Effect& e = c->generator;
    if (e.s("text") == text) return edit::Result::fail({});
    if (!e.s("runs").empty())
        e.strings["runs"] = textRunsJson(shiftTextRuns(parseTextRuns(e.s("runs")), QString::fromStdString(e.s("text", "Title")),
                                                        QString::fromStdString(text)));
    e.strings["text"] = text;
    return {};
}

const std::vector<Look>& looks() {
    static const std::vector<Look> list = {
        {"warm", "Warm", "color_correct", {{"temperature", 20}, {"saturation", 1.1}}},
        {"cool", "Cool", "color_correct", {{"temperature", -20}}},
        {"vivid", "Vivid", "color_correct", {{"contrast", 1.1}, {"saturation", 1.35}}},
        {"faded", "Faded", "color_correct", {{"contrast", 0.8}, {"saturation", 0.75}, {"lift", 0.04}}},
        {"black_white", "Black and white", "black_white", {}},
    };
    return list;
}

const Look* findLook(const std::string& id) {
    for (const Look& l : looks())
        if (l.id == id) return &l;
    return nullptr;
}

std::string lookOf(const Sequence& s, Id clip) {
    const Clip* c = edit::clipById(s, clip);
    if (!c || c->effects.size() != 1) return {};
    for (const Look& l : looks())
        if (c->effects[0].type == l.effect && c->effects[0] == lookEffect(l, c->effects[0].id)) return l.id;
    return {};
}

edit::Result setLook(Project& p, Sequence& s, Id clip, const std::string& look) {
    Clip* c = edit::clipById(s, clip);
    if (!c) return edit::Result::fail("No such clip");
    const std::string now = lookOf(s, clip);
    if (!c->effects.empty() && now.empty()) return edit::Result::fail("Its effects were set in Full mode");
    if (now == look) return edit::Result::fail({});
    const Look* l = look.empty() ? nullptr : findLook(look);
    if (!look.empty() && !l) return edit::Result::fail("No such look");
    c->effects.clear();  // (Simple's own look, if any)
    if (l) {
        // As the Inspector: the effect added from Add Effect, then each value set.
        c->effects.push_back(makeEffect(p, l->effect));
        Effect& e = c->effects.back();
        for (const auto& [name, value] : l->values) e.params[name].set(0, value);
    }
    return {};
}

Id nextInStory(const Sequence& s, Id clip) {
    const auto loc = where(s, clip);
    if (!loc || loc->track != kStoryTrack) return 0;
    const Track* t = track(s, kStoryTrack);
    if (loc->index + 1 >= t->clips.size()) return 0;
    const Clip& next = t->clips[loc->index + 1];
    return next.start == t->clips[loc->index].end() ? next.id : 0;
}

bool openEdge(const Sequence& s, Id clip, edit::Edge edge) {
    const auto loc = where(s, clip);
    if (!loc || loc->track != kStoryTrack) return false;
    const Track* t = track(s, kStoryTrack);
    const Clip& c = t->clips[loc->index];
    if (edge == edit::Edge::Out) return !nextInStory(s, clip);
    return loc->index == 0 || t->clips[loc->index - 1].end() != c.start;
}

namespace {
// The fade at a clip's edge on its row ("in": from nothing into it), or null.
const Transition* fadeAt(const Sequence& s, TrackRef row, Id clip, edit::Edge edge) {
    const bool in = edge == edit::Edge::In;
    return clip ? findTransition(track(s, row), in ? 0 : clip, in ? clip : 0) : nullptr;
}
}  // namespace

bool fadeOf(const Sequence& s, Id clip, edit::Edge edge) {
    const Transition* t = fadeAt(s, kStoryTrack, clip, edge);
    return t && simpleTransition(*t, TrackKind::Video);
}

bool fullModeFade(const Sequence& s, Id clip, edit::Edge edge) {
    const Transition* t = fadeAt(s, kStoryTrack, clip, edge);
    return t && !simpleTransition(*t, TrackKind::Video);
}

edit::Result setFade(Project& p, Sequence& s, Id clip, edit::Edge edge, bool on) {
    if (!onStory(s, clip)) return edit::Result::fail("Not a clip of the story");
    if (!openEdge(s, clip, edge)) return edit::Result::fail("It meets another clip there: choose a cut or a dissolve");
    if (fullModeFade(s, clip, edge)) return edit::Result::fail("Its fade was set in Full mode");
    const Id sound = soundOf(s, clip);
    if (on == fadeOf(s, clip, edge)) return edit::Result::fail({});
    if (on) {
        edit::Result r = edit::addTransition(p, s, clip, edge, "cross_dissolve", second(s));
        // (a fade the sound has already, made in Full mode, is left as it is)
        if (r.ok && sound && !fadeAt(s, kSoundTrack, sound, edge)) {
            edit::Result a = edit::addTransition(p, s, sound, edge, "crossfade", second(s));
            if (!a.ok) return a;
        }
        return r;
    }
    // Off: Simple's own dissolve and crossfade go; a sound fade of another type, made in Full mode, stays.
    if (const Transition* t = fadeAt(s, kStoryTrack, clip, edge)) edit::removeTransition(s, t->id);
    if (const Transition* t = fadeAt(s, kSoundTrack, sound, edge); t && simpleTransition(*t, TrackKind::Audio))
        edit::removeTransition(s, t->id);
    return {};
}

bool dissolveAfter(const Sequence& s, Id clip) {
    const Id next = nextInStory(s, clip);
    const Transition* t = next ? findTransition(track(s, kStoryTrack), clip, next) : nullptr;
    return t && t->type == "cross_dissolve";
}

edit::Result setDissolveAfter(Project& p, Sequence& s, Id clip, bool on) {
    const Id next = nextInStory(s, clip);
    if (!next) return edit::Result::fail("No clip follows it");
    const Transition* now = findTransition(track(s, kStoryTrack), clip, next);
    if (now && !simpleTransition(*now, TrackKind::Video)) return edit::Result::fail("Its transition was set in Full mode");
    if (on == (now != nullptr)) return edit::Result::fail({});
    const Id sound = soundOf(s, clip), nextSound = soundOf(s, next);
    if (on) {
        edit::Result r = edit::addTransition(p, s, clip, edit::Edge::Out, "cross_dissolve", second(s));
        // (a transition the sound has already there, made in Full mode, is left as it is)
        if (r.ok && sound && nextSound && !findTransition(track(s, kSoundTrack), sound, nextSound)) {
            edit::Result a = edit::addTransition(p, s, sound, edit::Edge::Out, "crossfade", second(s));
            if (!a.ok) return a;
        }
        return r;
    }
    edit::removeTransition(s, now->id);
    // Simple's own crossfade goes; a sound transition of another type, made in Full mode, stays.
    if (sound && nextSound)
        if (const Transition* t = findTransition(track(s, kSoundTrack), sound, nextSound); t && simpleTransition(*t, TrackKind::Audio))
            edit::removeTransition(s, t->id);
    return {};
}

}  // namespace montage::simple
