// Montage — timeline editing operations.
//
// Every function here mutates a Sequence in place and keeps the invariants
// (clips sorted, never overlapping on a track, transitions referencing
// adjacent clips). Callers snapshot the Project beforehand for undo
// (see History.h), so operations either succeed or leave the model in a
// consistent state; they never need to be reversible themselves.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Model.h"

namespace montage::edit {

struct Result {
    bool ok = true;
    std::string error;
    FrameTime applied = 0;     // delta actually applied (interactive ops clamp)
    std::vector<Id> created;   // ids of clips created by the operation
    static Result fail(std::string e) { return Result{false, std::move(e), 0, {}}; }
};

enum class Edge { In, Out };
enum class TrimMode { Normal, Ripple };

// ---- Lookup ---------------------------------------------------------------
struct ClipLoc {
    TrackRef track;
    size_t index = 0;
};
std::optional<ClipLoc> locate(const Sequence& s, Id clipId);
Clip* clipById(Sequence& s, Id clipId);
const Clip* clipById(const Sequence& s, Id clipId);
const Clip* clipAt(const Sequence& s, TrackRef t, FrameTime frame);
// The clip ids sharing a link group with `clipId`, including itself.
std::vector<Id> linkedClips(const Sequence& s, Id clipId);
std::vector<Id> expandLinks(const Sequence& s, const std::vector<Id>& ids);
// Number of source frames available for a clip (kInfiniteFrames for stills/generators).
FrameTime sourceLimit(const Project& p, const Sequence& s, const Clip& c);
bool trackEmpty(const Track& t, FrameTime a, FrameTime b, const std::vector<Id>& ignore = {});

// ---- Primitive helpers -------------------------------------------------------
// Returns the part of `c` covering timeline [from, to) (must lie inside the clip).
Clip subClip(const Clip& c, FrameTime from, FrameTime to);
// Shifts keyframes of every parameter in the clip by `delta` frames.
void shiftKeyframes(Clip& c, FrameTime delta);
// Fresh ids for a copied clip's effects, its own (transform, sound, generator, timing) with those added to it, those of
// the grades put aside and of its trim passes: it may come from another project, whose numbers this one has yet to give
// out, and an effect given one of them later would be taken for the clip's own.
void freshEffectIds(Project& p, Clip& c);
void normalize(Track& t);
void clearRange(Project& p, Track& t, FrameTime a, FrameTime b);
// Splits clip at index into [start,t) and [t,end); returns the new right-hand id or 0.
Id splitClip(Project& p, Track& t, size_t index, FrameTime frame);
// Opens a gap of `len` frames at `at` on the given tracks (splitting clips that span it).
void rippleOpen(Project& p, Sequence& s, FrameTime at, FrameTime len, const std::vector<TrackRef>& tracks);
// Tracks affected by a ripple on `primary`: the primary tracks plus every
// other unlocked, sync-locked track.
std::vector<TrackRef> rippleTracks(const Sequence& s, const std::vector<TrackRef>& primary);

// ---- Edits -------------------------------------------------------------------
Result overwrite(Project& p, Sequence& s, TrackRef t, Clip clip);
Result insert(Project& p, Sequence& s, TrackRef t, Clip clip);
// Places a media item on the timeline (video and/or linked audio; only what `useVideo` and `useAudio` allow:
// Video Only and Audio Only).
// srcIn / srcOut are in sequence frames; srcOut < 0 means "to the end".
Result placeMedia(Project& p, Sequence& s, Id mediaId, FrameTime at, double srcIn, double srcOut,
                  TrackRef videoTrack, TrackRef audioTrack, bool insertMode, bool useVideo = true, bool useAudio = true);
// A stretch of a sound file's samples, [first, first + count) at `rate`, on the audio track from frame `at`, to the
// sample: its first sample heard at the start of that frame, the rest of its last frame silent (Clip::tail), the file's
// last samples included. For the sound library (media/SoundLibrary.h).
Result placeSoundRange(Project& p, Sequence& s, Id mediaId, FrameTime at, int64_t first, int64_t count, int rate, TrackRef audioTrack,
                       bool insertMode);
// Place on Top: the media on the first tracks above the video target (the audio target or after it) with nothing
// over its length, new tracks when none have room. Nothing already in the sequence moves.
Result placeOnTop(Project& p, Sequence& s, Id mediaId, FrameTime at, double srcIn, double srcOut, TrackRef videoTrack,
                  TrackRef audioTrack, bool useVideo = true, bool useAudio = true);
// Ripple Overwrite: the clip and the clips linked to it give way to the media range at its start, and everything
// after moves by the difference in length.
Result rippleOverwrite(Project& p, Sequence& s, Id clipId, Id mediaId, double srcIn, double srcOut, TrackRef videoTrack,
                       TrackRef audioTrack, bool useVideo = true, bool useAudio = true);
// Audio roles (Clip::role). The standard ones, then any others the sequence's clips use, in that order.
extern const std::vector<std::string> kStandardRoles;  // Dialogue, Music, Effects
std::vector<std::string> sequenceRoles(const Sequence& s);
// Gives the audio clips among `clips`, and the audio clips linked to video ones among them, the role ("" clears it).
// Returns how many changed.
int setClipRole(Sequence& s, const std::vector<Id>& clips, const std::string& role);
// Lip Sync (media/LipSync.h) to audio track `audioTrack` (0-based) on every picture clip (not generated) playing while
// one of its clips plays: added, or its Sound From pointed at the track where it has one. Returns how many clips changed.
int lipSyncToTrack(Project& p, Sequence& s, int audioTrack);
bool roleMuted(const Sequence& s, const std::string& role);
void setRoleMuted(Sequence& s, const std::string& role, bool muted);
// Reverse Match Frame: where the timeline shows a source frame (in sequence frames of the media) of a
// media item: per enabled clip playing it, on any track, the timeline frame nearest it; by time, then track.
struct FrameUse {
    Id clip = 0;
    TrackRef track;
    FrameTime at = 0;
};
std::vector<FrameUse> sourceFrameUses(const Sequence& s, Id mediaId, double srcFrame);
// Match Frame through nested sequences and multicam clips: the file shown at frame t of the sequence
// and its frame (in `s`'s frames, as the Source monitor takes them), from the topmost visible video clip that is
// not a generator, descending into a nested sequence's own topmost clip there (a multicam into its angle).
struct SourceMatch {
    Id media = 0;
    double frame = 0;
    Id clip = 0;  // the clip in `s` it was found under
};
std::optional<SourceMatch> matchSource(const Project& p, const Sequence& s, FrameTime t);
// Smart Insert's point: the clip start or end on the track nearest the frame (the frame itself on an empty track).
FrameTime nearestEdit(const Sequence& s, TrackRef t, FrameTime frame);
Result razor(Project& p, Sequence& s, TrackRef t, FrameTime frame);
Result razorAll(Project& p, Sequence& s, FrameTime frame);
Result removeClips(Project& p, Sequence& s, const std::vector<Id>& ids, bool ripple);
// Strip Silence: each clip keyed in `keep` cut to those ranges of sequence frames (what lies between them
// in the clip removed, leaving gaps), and with `withLinked` its linked clips cut alike where they run with it (pieces
// of a pair linked to each other again). `applied` is the number of pieces removed.
Result stripSilence(Project& p, Sequence& s, const std::map<Id, std::vector<std::pair<FrameTime, FrameTime>>>& keep, bool withLinked);
Result moveClips(Project& p, Sequence& s, const std::vector<Id>& ids, FrameTime delta, int videoTrackDelta,
                 int audioTrackDelta, bool insertMode = false);
Result trim(Project& p, Sequence& s, Id clipId, Edge edge, FrameTime delta, TrimMode mode, bool includeLinked = true);
Result roll(Project& p, Sequence& s, Id leftClip, Id rightClip, FrameTime delta);
// Extend Edit: the clip's edge nearest `target`
// (the one on that side when `target` is beyond it) moved to `target`: rolled with the clip that meets it there,
// else trimmed into the gap or back. Linked clips follow; `applied` says how far it went (media can end sooner).
Result extendEdit(Project& p, Sequence& s, Id clip, FrameTime target);
Result slip(Project& p, Sequence& s, Id clipId, FrameTime delta);
Result slide(Project& p, Sequence& s, Id clipId, FrameTime delta);
Result setSpeed(Project& p, Sequence& s, Id clipId, double speed, bool ripple, bool reverse = false,
                bool includeLinked = true);
// Maintain Audio Pitch on a clip and the clips linked to it (its sound): sped-up or slowed sound keeps its pitch.
// False if nothing changed (or no such clip).
bool setMaintainPitch(Project& p, Sequence& s, Id clipId, bool on);
Result closeGap(Project& p, Sequence& s, TrackRef t, FrameTime frame);
// Pasting a copied gap: `length` frames of empty space opened at `at` on the track, splitting a
// clip there and pushing what follows (and the same on sync-locked tracks), as an insert edit does.
Result insertGap(Project& p, Sequence& s, TrackRef t, FrameTime at, FrameTime length);
// Delete Gaps: every stretch where no track
// has anything is closed, so nothing slips out of sync; what follows moves up, with the captions, sequence markers and
// track automation after it. The empty start of the cut too when `leading`. A gap is left when a locked track has
// clips after it (they could not move with the rest). `closed` receives how many gaps went and `frames` their total.
Result deleteGaps(Project& p, Sequence& s, bool leading = false, int* closed = nullptr, FrameTime* frames = nullptr);
// Clear Solo: the soloed tracks (as track ids), and all of them soloed again.
std::vector<Id> soloedTracks(const Sequence& s);
Result setSoloedTracks(Sequence& s, const std::vector<Id>& tracks);
Result liftRange(Project& p, Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& tracks);
Result extractRange(Project& p, Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& tracks);
Result linkClips(Project& p, Sequence& s, const std::vector<Id>& ids);
Result unlinkClips(Sequence& s, const std::vector<Id>& ids);
Result duplicateClips(Project& p, Sequence& s, const std::vector<Id>& ids, FrameTime at);
// Copies clips; returns copies positioned relative to the earliest start (start 0).
struct ClipboardItem {
    TrackRef track;
    Clip clip;
    std::vector<SharedNode> sharedNodes = {};  // the shared grade nodes its node graph shows (core/GradeGraph.h)
};
std::vector<ClipboardItem> copyClips(const Sequence& s, const std::vector<Id>& ids);
Result pasteClips(Project& p, Sequence& s, const std::vector<ClipboardItem>& items, FrameTime at, bool insertMode);

// ---- Editing from a sequence (selects reels, stacked timelines) --------------------------------------
// A stretch of a sequence as clips (every track, cut at `in` and `out`, starts counted from `in`) and the transitions
// between them, or chosen clips (with what they are linked to) and the transitions among them.
struct SequenceRange {
    std::vector<ClipboardItem> clips;
    std::vector<std::pair<TrackRef, Transition>> transitions;
    FrameTime length = 0;
};
SequenceRange copySequenceRange(const Sequence& s, FrameTime in, FrameTime out);
SequenceRange copySequenceClips(const Sequence& s, const std::vector<Id>& ids);
// Places such clips at `at`, their tracks moved so the lowest picture and sound tracks among them land on tracks
// `video` and `audio` (tracks added above as needed), links and transitions kept; with `insert` the target tracks
// (and the sync-locked others) open up first.
Result pasteRange(Project& p, Sequence& s, const SequenceRange& r, FrameTime at, int video, int audio, bool insert);
// A sequence edited in as its own clips: `source`'s
// clips from `in` to `out` (exclusive; -1 = its end) edited into `s` at `at` as themselves, not as one nested clip.
// Fails for `s` itself or a sequence that nests it, and for one at another frame rate (nest that). Only its picture or
// only its sound without `useAudio` or `useVideo`.
Result placeSequenceClips(Project& p, Sequence& s, Id source, FrameTime in, FrameTime out, FrameTime at, int video, int audio,
                          bool insert, bool useVideo = true, bool useAudio = true);
// Whether sequence `seq` is `target` or nests it anywhere inside.
bool sequenceUses(const Project& p, Id seq, Id target);

// ---- Transitions -----------------------------------------------------------------
Result addTransition(Project& p, Sequence& s, Id clipId, Edge edge, const std::string& type, FrameTime duration);
// Default transitions on a selection: a transition at both
// ends of each clip (one per edit point where two meet, a fade where a clip meets a gap), `videoType` on picture
// clips and `audioType` on sound. Clips on locked tracks are left. The transitions are in `created`.
Result addTransitionsToClips(Project& p, Sequence& s, const std::vector<Id>& clips, const std::string& videoType,
                             const std::string& audioType, FrameTime duration);
Result removeTransition(Sequence& s, Id transitionId);
Transition* transitionById(Sequence& s, Id id, TrackRef* where = nullptr);
// Timeline range covered by a transition on a track.
bool transitionRange(const Track& t, const Transition& tr, FrameTime& from, FrameTime& to);
// A transition's length: at least 2 frames; a dissolve between
// two clips stays centred on the edit and inside both, a fade inside its clip. Result::applied is the length set.
Result setTransitionDuration(Sequence& s, Id transitionId, FrameTime duration);

// ---- Editing staples -----------------------------------------------------------------
// The nearest clip edge (a clip's start or end on any track) before / after
// `frame`; -1 when there is none.
FrameTime previousClipEdge(const Sequence& s, FrameTime frame);
FrameTime nextClipEdge(const Sequence& s, FrameTime frame);
// Ripple trim to the playhead (Q and W): ripple-deletes from the previous edit to `frame`
// (previous) or from `frame` to the next edit, on every unlocked track.
Result rippleTrimToPlayhead(Project& p, Sequence& s, FrameTime frame, bool previous);

// Clip attributes for Paste Attributes and Remove Attributes.
enum Attribute : unsigned {
    AttrMotion = 1,      // position, scale, rotation, anchor, crop, flip (the transform but opacity)
    AttrOpacity = 2,     // opacity and blend mode
    AttrTimeRemap = 4,   // the Time Remapping curve and frame sampling
    AttrVolume = 8,      // clip gain and pan
    AttrEffects = 16,    // the effect stack (pasted ones are added after the clip's own); a node graph's aside
    AttrGrade = 32,      // the colour node graph with its nodes' effects (replacing the clip's)
    AttrTrims = 64,      // its trims for the sequence's trim passes (render/TrimPasses.h), replacing the clip's
    AttrAll = 127
};
// Copies the chosen attributes of `from` (a clip on a `fromKind` track,
// keyframes included) onto the clips: picture ones onto video clips, volume
// onto audio clips, effects onto clips of the same kind. `sharedNodes`: the
// shared grade nodes `from`'s graph shows (from its sequence).
Result pasteAttributes(Project& p, Sequence& s, const Clip& from, TrackKind fromKind, const std::vector<Id>& to,
                       unsigned what, const std::vector<SharedNode>& sharedNodes = {});
// Puts the chosen attributes back to their defaults (effects: removed).
Result removeAttributes(Project& p, Sequence& s, const std::vector<Id>& ids, unsigned what);

// Freezes video clip `clipId` from `frame` on: it is split there and the rest
// holds that frame (0 % Time Remapping). Returns the held part's id.
Result addFrameHold(Project& p, Sequence& s, Id clipId, FrameTime frame);
// Speed ramp presets: the clip's Time Remapping curve given a shape,
// eased between its points and scaled so the clip still plays the same stretch of footage in the same length
// (and so never runs past it); its linked clips of the same length follow. "none" takes the ramp away.
struct SpeedRampPreset {
    std::string id, name, description;
    std::vector<std::pair<double, double>> shape;  // (place in the clip 0..1, relative speed)
};
const std::vector<SpeedRampPreset>& speedRampPresets();
Result applySpeedRamp(Project& p, Sequence& s, Id clipId, const std::string& preset);

// Replace Edit: clip `clipId` shows media `mediaId` instead, in the same place
// and length with its effects and transform, the media's frame `srcAlign`
// (sequence frames) landing on timeline frame `at`. Linked clips follow.
Result replaceClip(Project& p, Sequence& s, Id clipId, Id mediaId, double srcAlign, FrameTime at);
// Replace Source of Selected: each of the clips (and the clips linked to them) shows media `mediaId` instead, in the
// same place and length with its effects: at the same source time (its in-point kept), or with `byTimecode` at the
// frame of the new media whose timecode matches the one it showed (both must have timecode). Generators are left. All
// or nothing: fails, naming the clip, where the new media does not cover one. `created` lists the clips repointed.
Result replaceSources(Project& p, Sequence& s, const std::vector<Id>& ids, Id mediaId, bool byTimecode);
// Fit to Fill: overwrites timeline frames [tlIn, tlOut] with source frames
// [srcIn, srcOut] (both inclusive, sequence frames), the speed changed to fit.
Result fitToFill(Project& p, Sequence& s, Id mediaId, double srcIn, double srcOut, FrameTime tlIn, FrameTime tlOut,
                 TrackRef videoTrack, TrackRef audioTrack);

// Swap with Previous / Next Clip: the clip
// and its neighbour on the track change places within the span they share
// (any gap between them stays between them); clips linked to each move with
// it. A transition between the two moves to their new edit; others on their
// edges are removed.
Result swapClip(Project& p, Sequence& s, Id clipId, bool withNext);

// Sort (the Timeline's Sort): the clips of a track, or the chosen ones on it (next to each other, nothing between them),
// put in order by name (numbers in names read as numbers), by source timecode, by reel (then timecode) or by scene and
// take (then timecode), and laid back to back from where the first of them started. Clips linked to each move with
// it; what follows them on their tracks (and on the tracks a ripple moves with them) moves by the gaps closed between
// them. A transition stays where its two clips are still neighbours in the same order. Equal keys keep their order.
// Fails with nothing changed when a track is locked or a clip would land on another.
enum class SortKey { Name, Timecode, Reel, Take };
Result sortClips(Project& p, Sequence& s, TrackRef track, const std::vector<Id>& clips, SortKey key, bool descending = false);

// ---- Duplicate frames ---------------------
// Where a video clip shows source frames that another video clip in the sequence also shows: timeline frames
// [from, to) of the clip, and a group number per media (the same group for every repeat of one file's frames).
struct DuplicateSpan {
    FrameTime from = 0, to = 0;
    int group = 0;
    bool operator==(const DuplicateSpan&) const = default;
};
std::map<Id, std::vector<DuplicateSpan>> duplicateFrames(const Sequence& s);

// ---- Close Up -------------------------------------------------
// A punched-in copy of a video clip over [from, to) on the track above it (added if needed), scaled `zoom` times
// its own size and moved so the point (u, v) of the media (fractions, e.g. a face) sits near the middle of the
// frame, a little above it, without uncovering the frame's edges. Video only; its effects come with it.
Result closeUp(Project& p, Sequence& s, Id clipId, FrameTime from, FrameTime to, double zoom, double u, double v);

// ---- Video layouts (split-screen templates) -------------------------------------------------------------------
// Sets the video clips' size, position and crop so they share the frame. The clips are taken from the lowest track
// up (and by start on a track). Side by side, top and bottom, three across and the 2 x 2 grid fill their cells,
// cropping what spills over (centred); picture in picture leaves the lowest clip full frame and puts each other one,
// whole, in a corner (`corner`: 0 top left, 1 top right, 2 bottom left, 3 bottom right; further clips go round
// bottom right, bottom left, top right, top left from there), `pipSize` of
// the frame's width; full frame puts them all back. `gap` is the space between and around cells, in pixels.
// Keys on those parameters are replaced; rotation, opacity and effects stay.
enum class Layout { FullFrame, PictureInPicture, SideBySide, TopAndBottom, ThreeAcross, Grid };
struct LayoutOptions {
    double gap = 0;
    int corner = 3;
    double pipSize = 0.3;
};
struct Cell {
    double x = 0, y = 0, w = 0, h = 0;  // sequence pixels, from the top left
};
// The cells of a layout for `n` clips (picture in picture: the full frame then the corners, with each corner's
// height to be set from its clip's shape).
std::vector<Cell> layoutCells(Layout layout, int n, int width, int height, const LayoutOptions& o);
Result arrangeLayout(const Project& p, Sequence& s, const std::vector<Id>& clips, Layout layout, const LayoutOptions& o = {});

// ---- Track folders -----------------------------------
// Puts tracks in a folder ("" takes them out). Fails for no tracks or a folder name with a slash.
Result setTrackFolder(Sequence& s, const std::vector<TrackRef>& tracks, const std::string& folder);
// The tracks of a kind in the folder, by index.
std::vector<int> folderTracks(const Sequence& s, TrackKind kind, const std::string& folder);
bool folderCollapsed(const Sequence& s, TrackKind kind, const std::string& folder);
void setFolderCollapsed(Sequence& s, TrackKind kind, const std::string& folder, bool collapsed);
// A folder's fader (a VCA: added to each of its tracks' faders in the mix), dB; 0 when unset.
double folderGain(const Sequence& s, TrackKind kind, const std::string& folder);
void setFolderGain(Sequence& s, TrackKind kind, const std::string& folder, double db);

// Buses and aux sends. Removing a bus sends the tracks routed to it to the master and drops the sends to it.
Result removeBus(Sequence& s, Id bus);
// A send from an audio track to a bus (one per bus: an existing one is updated); fails for an unknown track or bus.
Result setSend(Sequence& s, int audioTrack, Id bus, double levelDb, bool preFader);
Result removeSend(Sequence& s, int audioTrack, Id bus);
// Renames a folder (its tracks follow); fails if the new name is taken or empty.
Result renameFolder(Sequence& s, TrackKind kind, const std::string& from, const std::string& to);

// ---- Through edits (their indicators, and joining them) ----
// An edit the picture or sound runs straight through: the next clip starts where this one ends and plays the same
// media at the same speed from exactly where this one leaves off, with the same kind of effects and no transition
// between them (what a razor cut leaves). The outgoing clips' ids, on every track.
std::vector<Id> throughEdits(const Sequence& s);
// Joins a clip with the one after it across a through edit, and its linked clips across theirs: one clip each, with
// the outgoing clip's id, settings and keyframes. Fails when there is no through edit after it.
Result joinThroughEdit(Project& p, Sequence& s, Id clipId);
// Joins every through edit touching these clips (all of them when empty); how many were joined.
int joinThroughEdits(Project& p, Sequence& s, const std::vector<Id>& ids = {});

// ---- Auditions ----------------
// Adds media as alternative takes of a clip, each from a source in-point (sequence frames), the clip staying the
// pick. Takes must have what the track plays (pictures on a video track, sound on an audio track).
Result addTakes(Project& p, Sequence& s, Id clipId, const std::vector<std::pair<Id, double>>& media);
// Makes take `index` the pick: the clip plays it in the same place, keeping its length, effects and keyframes; clips
// linked to it that play the same media (its sound) follow.
// `linked` false: the clip alone (a VFX version: the production sound stays).
Result pickTake(Project& p, Sequence& s, Id clipId, int index, bool linked = true);
Result cycleTake(Project& p, Sequence& s, Id clipId, int step);  // the next (+1) or previous (-1) take, round
Result finalizeAudition(Project& p, Sequence& s, Id clipId);     // keeps the pick, forgets the other takes

// Sync: a linked clip playing the same media as its
// link group's picture (its first video clip; with none, its first clip) is out of sync when it starts somewhere other
// than where the picture shows the same moment: `frames` later (negative: earlier), more than half a frame either way.
// The reference is the group's first video clip of the same media (else its first such sound clip); clips of other
// media in the group (merged dual-system sound, a linked cutaway) are not compared.
struct SyncOffset {
    Id clip = 0, anchor = 0;
    double frames = 0;
};
std::vector<SyncOffset> syncOffsets(const Sequence& s);
double syncOffset(const Sequence& s, Id clipId);  // 0 when in sync or not comparable
// Back into sync: the clip moved by its offset (overwriting what is there, like any move), or its source slipped so
// it plays in sync where it is (refused past the media's ends).
Result moveIntoSync(Project& p, Sequence& s, Id clipId);
Result slipIntoSync(Project& p, Sequence& s, Id clipId);

// Clips that start at or after `frame` (Track Select Forward), on every track
// or only `track`.
std::vector<Id> clipsFrom(const Sequence& s, FrameTime frame, std::optional<TrackRef> track = {});

// ---- Sequences -------------------------------------------------------------------------
// A copy of sequence `id` with fresh ids throughout (clips, tracks, effects,
// transitions, link groups, buses, caption tracks), named `name` or
// "<name> Copy", added to the project with its own media bin item. Returns
// its id (0 if `id` is unknown).
// `clipIds`, if given, receives old clip id -> new clip id.
Id duplicateSequence(Project& p, Id id, const std::string& name = {}, std::map<Id, Id>* clipIds = nullptr);

// ---- Tracks & markers ---------------------------------------------------------------
TrackRef addTrack(Project& p, Sequence& s, TrackKind kind);
Result removeTrack(Sequence& s, TrackRef t);
void addMarker(Sequence& s, Marker m);
bool removeMarkerAt(Sequence& s, FrameTime frame);
// A clip marker on clip `id` at timeline frame `at`, on the moment of the clip's source shown there (replacing one
// already on that moment). False if the clip does not cover `at`.
bool addClipMarker(Sequence& s, Id id, FrameTime at, Marker m);
// Removes the clip's markers shown at timeline frame `at`.
bool removeClipMarkerAt(Sequence& s, Id id, FrameTime at);

// ---- Snapping & navigation -------------------------------------------------------------
std::vector<FrameTime> snapPoints(const Sequence& s, const std::vector<Id>& exclude, bool includePlayhead = true);
FrameTime snap(const std::vector<FrameTime>& points, FrameTime frame, FrameTime tolerance, bool* snapped = nullptr);
FrameTime nextEdit(const Sequence& s, FrameTime frame);
FrameTime prevEdit(const Sequence& s, FrameTime frame);

// The frame rate a sequence takes to be cut from footage at `fps`: that, up to 60 a second; high frame rates at the whole
// share of them that is a standard rate (120 and 240 at 60, 119.88 at 59.94, 100 at 50), and stop motion and slow screen
// recordings at the multiple of theirs that is one (12 at 24, 15 at 30), so titles and movement are smooth over them.
Rational sequenceRateFor(Rational fps);
// Adopts the media's frame size, rate (sequenceRateFor) and, for HDR footage, colour space (in place of the Rec.709 a new
// sequence has, not one chosen: Sequence::colorSpaceChosen) if the sequence is still empty
// (like "match sequence settings to clip"); its playhead, In, Out and markers stay at the moments they were. Returns true
// if anything changed.
bool matchSequenceToMedia(Sequence& s, const MediaItem& m);

// ---- Nesting --------------------------------------------------------------------------
// Moves the clips into a new sequence and replaces them with a compound clip.
// The effect chain owned by `owner`: a clip's effects, an audio track's
// inserts, a bus's effects, or (the sequence's own id) the master effects.
// `origin` receives the timeline frame its keyframes count from.
std::vector<Effect>* effectChain(Sequence& s, Id owner, FrameTime* origin = nullptr);
Effect* ownedEffect(Sequence& s, Id owner, Id effect, FrameTime* origin = nullptr);

// Render and Replace: points an audio clip at `media` (its sound with its
// effects baked in, from the clip's first frame), dropping the effects and
// remembering the clip as it was. Restore puts the original back, keeping
// trims made since.
Result replaceWithRender(Sequence& s, Id clip, Id media);
Result restoreUnrendered(Sequence& s, Id clip);

Result makeCompound(Project& p, Sequence& s, const std::vector<Id>& ids, const std::string& name);
// Nest In to Out: each unlocked track of `tracks` cut at frames `a` and `b`, and what lies between (linked sound with
// its picture) moved into a new sequence of the same tracks, gaps kept, and replaced by one compound clip from `a` to
// `b` on the lowest video and audio tracks that had any (a range of sound alone nests as sound; one ending in an empty
// stretch is as long all the same). Its picture and sound are the range's as they were, or it is refused before
// anything is cut:
//  - a muted track, or an audio track silenced by another's solo, takes no part (its clips would be seen or heard
//    inside the compound), as a locked one takes none;
//  - a transition across In or Out goes in whole: the nest starts where it starts (or ends where it ends) on every
//    track taking part, the frames outside In and Out it mixes carried in, and the compound is cut at In and Out, its
//    pieces either side playing them as before (created: the clips from In to Out first, then those pieces);
//  - a video track that stays (locked or left out) with a picture between two that are nested keeps its place: the
//    tracks below and above it are nested apart, a compound each (the second named `name` 2, and so on), linked;
//  - several audio tracks mixed alike (no inserts or sends, the same pan, output and automation) play through the
//    lowest one's mix, each track's fader (and folder fader) difference going into the nested sequence; mixed apart,
//    each track's own fader, pan, inserts and automation go into the nested sequence with it, and the compound's sound
//    goes on a track whose mix changes nothing (one of theirs, another free over the range, else a new one). Tracks
//    mixed apart that send to buses, feed different buses or are in a surround mix are refused.
Result nestRange(Project& p, Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& tracks, const std::string& name);
// The locked tracks among `tracks` with clips in [a, b): nestRange leaves their clips where they are (above or below
// the compound, or between two), which a user is told before anything is cut.
std::vector<TrackRef> nestRangeStays(const Sequence& s, FrameTime a, FrameTime b, const std::vector<TrackRef>& tracks);

// ---- Sound to the sample ------------------------------------------------------------------
// An audio clip's sound moved (picture and linked clips left where they are), its start or end trimmed (positive
// shortens), or what it plays slipped, by `samples` at `rate`: within its first and last frames (Clip::head and
// tail) where it can, else into the frames beside, which must be free on its track. Its keys go with its sound when
// it moves. Fails for a clip not on an audio track, one with a speed ramp, one in a transition whose frames would
// change, a move or trim into another clip, a trim to nothing, or past either end of its media.
enum class SampleEdit { Move, TrimStart, TrimEnd, Slip };
Result editSoundSamples(const Project& p, Sequence& s, Id clip, SampleEdit what, int64_t samples, int rate);
// Where the clip's sound starts and ends, in timeline frames (fractional).
inline double soundStart(const Clip& c) { return double(c.start) + c.head; }
inline double soundEnd(const Clip& c) { return double(c.end()) - c.tail; }

}  // namespace montage::edit
