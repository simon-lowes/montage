// Montage — the story row's view of a cut (Simple mode) and the edits it makes.
//
// Simple mode shows a sequence as rows: the story (the clips on V1, in order, each with its own sound on A1, linked to
// it), titles above (V2), music (A2) and voice (A3) below. Nothing is converted: the rows are the sequence's own
// tracks, and every edit here is made with the existing edit operations (core/EditOps.h) that Full mode's controls use,
// so a Simple change and the same change made in Full mode give the same project. The caller makes each one undo step
// (app/EditorState's edit).
//
// Work Simple cannot show is left as it is: a clip with a grade, a mask, effects, keyframes and so on is marked as
// edited in Full mode (fullModeWork) and its settings are not touched by Simple's controls. A cut too complex to show
// as rows (tooComplex) is shown read-only; makeSimpleCopy makes a new sequence from it that Simple can edit, leaving the
// original alone.
#pragma once

#include <string>
#include <vector>

#include "EditOps.h"
#include "Model.h"

namespace montage::simple {

// The tracks the rows are.
inline constexpr TrackRef kStoryTrack{TrackKind::Video, 0};
inline constexpr TrackRef kSoundTrack{TrackKind::Audio, 0};
inline constexpr TrackRef kTitleTrack{TrackKind::Video, 1};
inline constexpr TrackRef kMusicTrack{TrackKind::Audio, 1};
inline constexpr TrackRef kVoiceTrack{TrackKind::Audio, 2};

// One clip of a row. For the story: the picture clip, and its own sound (the A1 clip linked to it; 0 for a still or a
// silent shot).
struct RowClip {
    Id clip = 0;
    Id sound = 0;
    FrameTime start = 0, duration = 0;
    bool fullModeWork = false;  // shows the "edited in Full mode" badge
};

struct Story {
    std::vector<RowClip> story, titles, music, voice;
};

// The rows of a sequence. (Clips on other tracks are not shown: a cut that has any is tooComplex.)
Story storyOf(const Project& p, const Sequence& s);

// ---- Work done in Full mode -------------------------------------------------------------------------------------------

// Why a clip carries work Simple cannot show (none: it shows the badge-free clip): effects other than one of Simple's
// looks, a colour node graph, a compositing graph, grade versions or a colour group, keyframes or an expression on any
// setting, a transform other than fit or fill, pan, a speed other than half, normal or double, a speed ramp, reverse,
// a blend mode, being turned off, animations, takes, an Auto Duck kept up to date, a render-and-replace, an EXR layer,
// sound placed between frames, a graphic's own fields or trim passes. For a story clip its own sound counts too, and a
// transition at its end that Simple cannot show (anything but a dissolve, or a fade at the start or end).
std::vector<std::string> fullModeWorkOf(const Project& p, const Sequence& s, Id clip);
bool hasFullModeWork(const Project& p, const Sequence& s, Id clip);

// Why the cut is too complex to show as rows, "" when it is not. The rule:
//  - it is a multicam clip's sequence, or plays a nested sequence (a compound or multicam clip) anywhere;
//  - pictures on a track above V2, or on V2 anything but generated graphics (titles);
//  - sound on a track below A3;
//  - on V1 or A1, a picture whose sound is not one clip on A1 beside it (same start and length, linked), sound on A1
//    that is not a picture's own, or a clip linked to clips on other rows (split edits, a cutaway's sound);
//  - a locked track, or tracks grouped for editing (an edit on one is made on the others).
// Clip settings never make a cut too complex: they make badges.
std::string tooComplex(const Project& p, const Sequence& s);

// A new sequence Simple can edit, made from sequence `id` and named "<name> (simple copy)": V1's clips (nested ones
// left out) with their own sound on A1 beside them, titles and other graphics on V2 where they fit, other sound on A2
// or A3 where it fits, dissolves and fades kept between what stays; the rest left out (`leftOut`: how many clips).
// Clips keep their own settings. The original sequence is not changed. Made active; returns its id (0 for no such
// sequence).
Id makeSimpleCopy(Project& p, Id id, int* leftOut = nullptr);

// ---- The story row's edits (each Full mode's own edit operation) -------------------------------------------------------

// Media into the story before story clip `index` (the end when past it), as an insert edit on V1 and A1: its picture
// and its sound together, linked, what follows moved on. Sound alone goes to the end of the music row instead.
edit::Result addToStory(Project& p, Sequence& s, Id media, int index);
// Media on the music or voice row at `at` (sound only), or a title on the titles row, as overwrite edits. The rows'
// tracks are added when the sequence lacks them. Music placed by Simple plays under the cut: a music row it starts
// (its track empty) is not sync-locked, so story edits leave it where it is; a track already holding clips keeps its
// sync lock as Full mode left it.
edit::Result addMusic(Project& p, Sequence& s, Id media, FrameTime at);
edit::Result addVoice(Project& p, Sequence& s, Id media, FrameTime at);
edit::Result addTitle(Project& p, Sequence& s, FrameTime at, const std::string& text);
// A story clip moved to place `index` among the story clips, by swapping it with its neighbours (edit::swapClip): its
// sound comes with it and the cut keeps its gaps (none). One place is Full mode's Swap (the dissolve between the two
// goes to their new edit); over more places, every transition between clips still next to each other stays, of
// whatever type, on the pictures and the sound, as do fades whose edge still meets nothing.
edit::Result moveInStory(Project& p, Sequence& s, Id clip, int index);
// A story clip's start or end trimmed by `delta` frames (positive: later), picture and sound together, rippling what
// follows (edit::trim, ripple). Music, voice and title clips are trimmed without the ripple.
edit::Result trimClip(Project& p, Sequence& s, Id clip, edit::Edge edge, FrameTime delta);
// The story clip under `frame` split there, picture and sound together (Full mode's Add Edit on V1).
edit::Result splitAt(Project& p, Sequence& s, FrameTime frame);
// A clip and what is linked to it deleted; on the story row the gap closes (Ripple Delete).
edit::Result removeClip(Project& p, Sequence& s, Id clip);
// A music, voice or title clip moved along its row by `delta` frames (edit::moveClips).
edit::Result moveOnRow(Project& p, Sequence& s, Id clip, FrameTime delta);
// Two music, voice or title clips of one row change places (a clip dropped on another): each keeps its length, those
// between keep their order, and the row keeps its span and the gaps between clips their lengths (edit::swapClip, one
// neighbour at a time); transitions between clips still next to each other stay, as moveInStory keeps them.
edit::Result swapOnRow(Project& p, Sequence& s, Id clip, Id other);

// ---- Clip settings (each what Full mode's own control writes) ----------------------------------------------------------

// A clip's sound clip: a story clip's own sound, or the clip itself on a sound row; 0 for none.
Id soundOf(const Sequence& s, Id clip);
// Volume (dB) of the clip's sound: its Volume "Gain (dB)", as the Inspector sets it. Refused when keyed.
edit::Result setVolume(Project& p, Sequence& s, Id clip, double db);
double volumeOf(const Sequence& s, Id clip);
// Half (0.5), normal (1) or double (2) speed, keeping the sound's pitch: Speed/Duration's own operations
// (edit::setMaintainPitch, then edit::setSpeed, rippled). The speed it has already is no edit (Maintain Pitch left).
edit::Result setSpeed(Project& p, Sequence& s, Id clip, double speed);
// Fit (false) or fill (true): the Transform "Fit" setting. Refused when Simple cannot show it (fitShown false).
edit::Result setFill(Project& p, Sequence& s, Id clip, bool fill);
// Whether the clip's Fit is fit or fill, not keyed and without an expression (else it was set in Full mode).
bool fitShown(const Sequence& s, Id clip);
bool fillOf(const Sequence& s, Id clip);
// A title's text, as the Inspector sets it (its styled runs kept on their characters).
edit::Result setText(Project& p, Sequence& s, Id clip, const std::string& text);
// Looks: one effect from the effect catalog with set values, put after the clip's effects as the Inspector's Add
// Effect does, then its values set as the Inspector sets them. "" = none.
struct Look {
    std::string id, name;  // name: plain English for the control
    std::string effect;    // the catalog effect
    std::vector<std::pair<std::string, double>> values;
};
const std::vector<Look>& looks();
const Look* findLook(const std::string& id);
// The clip's look ("" none). With other effects on it, the look shown is "" and the clip has Full-mode work.
std::string lookOf(const Sequence& s, Id clip);
// Refused when the clip has effects Simple did not put there.
edit::Result setLook(Project& p, Sequence& s, Id clip, const std::string& look);
// A fade in at the start (or out at the end) of a story clip that meets nothing there: Add Transition on its picture
// and Add Audio Crossfade on its sound, one second long; off removes them (Delete Transition). Only Simple's own kind
// is touched: refused when the picture's fade there is another type (fullModeFade), and a sound fade of another type
// is left as it is.
edit::Result setFade(Project& p, Sequence& s, Id clip, edit::Edge edge, bool on);
// Whether the picture fades there with a dissolve (Simple's fade).
bool fadeOf(const Sequence& s, Id clip, edit::Edge edge);
// Whether the picture's fade there is another type, made in Full mode (the box shows it as neither and leaves it).
bool fullModeFade(const Sequence& s, Id clip, edit::Edge edge);
// Whether the clip's start or end meets nothing (a fade can go there).
bool openEdge(const Sequence& s, Id clip, edit::Edge edge);
// A dissolve (or a cut) between a story clip and the next one: Add Transition and Add Audio Crossfade, one second
// long, or Delete Transition. Refused when the pictures' transition is another type; a sound transition of another
// type is left as it is.
edit::Result setDissolveAfter(Project& p, Sequence& s, Id clip, bool on);
bool dissolveAfter(const Sequence& s, Id clip);
// A story clip's next clip (touching its end), or 0.
Id nextInStory(const Sequence& s, Id clip);

}  // namespace montage::simple
