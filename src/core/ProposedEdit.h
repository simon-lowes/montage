// Montage — proposed edits: an edit plan offered by a script, an agent's tool or (later) a suggestion, which the editor
// can look at as a temporary cut without the project changing, use in one undo step, or dismiss for good.
//
// A plan is which source moments go where, in order, and a few finishing touches (an opening title, music under the
// cut). It is built from the project's own data: media items and their in and out points, never from looking at a
// rendered video. Each moment is placed with its picture and its own sound together, linked, one after another on the
// first video and audio tracks; nothing is laid over a shot's own sound. A plan is a whole edit, never a template with
// slots to fill.
//
// Used, a plan becomes a new version of the cut beside the one it was made for (a copy of that sequence's settings and
// tracks holding the plan's cut, made the active sequence), or, when the proposer asks, the cut of that sequence
// itself, its clips replaced. Either way the caller makes it one undo step (app/EditorState's edit, or a tool's save).
//
// Every plan has a fingerprint: which source moments, in what order. A dismissed fingerprint is kept in the user's
// own store (Montage's settings, beside the Preferences) and is refused from then on, until the user clears the store
// in Edit › Preferences.
#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Model.h"

namespace montage::proposal {

// Where a moment's subject is at one time: media seconds, and fractions of the picture across and down.
struct Framing {
    double t = 0, x = 0.5, y = 0.5;
    bool operator==(const Framing&) const = default;
};

// One source moment: a stretch of a media item, in seconds of the media.
struct Moment {
    Moment() = default;
    Moment(Id m, double from, double to, std::vector<Framing> where = {}) : media(m), in(from), out(to), subject(std::move(where)) {}
    Id media = 0;
    double in = 0, out = 0;
    // For a plan in another shape: where the moment's subject is, in time order (media/Reframe finds it), for its
    // picture to be framed round; empty: centred. Not part of the fingerprint.
    std::vector<Framing> subject;
    bool operator==(const Moment&) const = default;
};

// How many frames a moment lasts in a cut at `fps`, as it is placed there: its in and its out each taken to frames
// first, then their difference rounded (at least one frame).
int64_t momentFrames(const Moment& m, double fps);

// Finishing touches, none of which change the fingerprint.
struct Polish {
    std::string title;        // an opening title over the start of the cut ("" for none)
    double titleSeconds = 3;  // its length
    Id music = 0;             // a sound item played under the whole cut from its start, on an audio track of its own
    std::string captions;     // captions from what is said, in this caption look (core/Captions.h), "" for none
    bool operator==(const Polish&) const = default;
};

enum class ApplyAs { NewVersion, Current };

// A plan that polishes the cut it is for instead of building one (the polish ideas: pauses and filler words taken
// out, the sound levelled, music lowered under speech, a shaky shot steadied, a dark one brightened, a title, fades,
// a shorter length): that sequence changed with the existing tools, on a copy, everything else on it kept as it was.
// Used, the changed sequence itself becomes the new version (or the cut); nothing is built from the moments, which
// then list the source moments it plays (momentsOf), for the fingerprint. `from` is what the cut was when the plan
// was made (stateOf): a plan for a cut that has changed since is refused.
struct PolishedCut {
    Sequence cut;
    std::string from;
    bool operator==(const PolishedCut&) const = default;
};
// A polished cut shared between copies of a plan, read-only, and compared by what it holds.
struct PolishedRef : std::shared_ptr<const PolishedCut> {
    using std::shared_ptr<const PolishedCut>::shared_ptr;
    bool operator==(const PolishedRef& o) const { return get() == o.get() || (get() && o.get() && *get() == *o.get()); }
};

struct EditPlan {
    std::string title;     // what the proposer calls it
    std::string proposer;  // who offers it (a tool, a script)
    Id sequence = 0;       // the cut it is for (0: the active sequence)
    ApplyAs applyAs = ApplyAs::NewVersion;
    std::vector<Moment> moments;
    Polish polish;
    // The frame's shape, width:height (9:16 for a phone); both 0: the sequence's own. In another shape the cut keeps
    // the sequence's shorter side, and each picture fills the frame, framed round its moment's subject.
    int shapeW = 0, shapeH = 0;
    PolishedRef polished;  // null but for a plan that polishes a cut (not part of its JSON form)
    bool operator==(const EditPlan&) const = default;
};

// The source moments a cut plays, in order: its first video track that has clips of media (its first audio track when
// no video track has), each clip a moment (titles and other generated clips, nested sequences and disabled clips
// left out).
std::vector<Moment> momentsOf(const Project& p, const Sequence& s);
// What a sequence's cut is now ("sha256:" and 64 hexadecimal digits over its tracks, their clips and transitions),
// so a plan made for it can tell when it has changed.
std::string stateOf(const Sequence& s);

// The plan's fingerprint ("sha256:" and 64 hexadecimal digits): which source moments, in order, each its media's file
// (its path, or its name when it has none) and its in and out to the millisecond. The title, the proposer, the target
// and the finishing touches are left out, so one cut offered twice is known as the same.
std::string fingerprint(const Project& p, const EditPlan& plan);

// What is wrong with the plan in this project ("" when nothing is): no moments, a media item it does not have, one
// with neither picture nor sound, a nested sequence, an out not after its in or past the media's end, no such sequence;
// for a polished cut also moments that are not the ones it plays, and a cut that has changed since the plan was made.
std::string check(const Project& p, const EditPlan& plan);

// The sequence the plan is for (its own, or the active one), or 0.
Id targetOf(const Project& p, const EditPlan& plan);

// The cut alone, for a player to show: a copy of the project with the plan's cut as a sequence of its own (out of the
// bin), its id in `sequence`. The project itself is not touched. False, with why, when the plan does not check.
bool preview(const Project& p, const EditPlan& plan, Project& out, Id* sequence, std::string* error = nullptr);

// Uses the plan: as a new version beside its sequence (named after it, "v2", "v3"..., made active) or, for
// ApplyAs::Current, as that sequence's cut, its clips replaced (a polished cut: the sequence it holds, with ids of its
// own). Returns the sequence holding the cut (0, with why, when the plan does not check; the project is then
// unchanged).
Id apply(Project& p, const EditPlan& plan, std::string* error = nullptr);

// A plan as JSON, the form tools and scripts give it in (a polished cut is made in the editor and has none: its JSON
// is its moments only):
// {"title", "proposer", "sequence" (a name or an id), "apply_as": "new_version" | "current",
//  "moments": [{"media": an id, a file's path or an item's name, "in", "out": seconds or timecode,
//               "subject": [[seconds, x, y], ...]}],
//  "title_text", "title_seconds", "music": a media item as for a moment, "captions": a caption look,
//  "shape": "9:16"}.
bool planFromJson(const QJsonObject& o, const Project& p, EditPlan& out, QString* error = nullptr);
QJsonObject planToJson(const Project& p, const EditPlan& plan);
// The cut the plan makes, for showing or a tool's answer: each moment's place in it (seconds), and its length.
QJsonObject cutSummary(const Project& p, const EditPlan& plan);

// ---- The dismissed store: the user's own, in Montage's settings ----------------------------------------------------

struct Dismissed {
    std::string fingerprint;
    std::string title;  // what the plan was called when it was dismissed
    QDateTime when;     // (UTC)
};
bool isDismissed(const std::string& fingerprint);
// Kept from now on (dismissing it again only updates its title and time).
void dismiss(const std::string& fingerprint, const std::string& title);
// Newest first.
std::vector<Dismissed> dismissed();
void forget(const std::string& fingerprint);
void clearDismissed();

}  // namespace montage::proposal
