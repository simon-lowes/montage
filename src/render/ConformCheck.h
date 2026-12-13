// Montage — conform check against the offline reference: the editor's reference movie (the offline cut as it was
// signed off) laid against a sequence built from a list (an imported XML, AAF or EDL), and each shot of the sequence
// compared with it. A shot can match; show its source at another frame (slipped); show another take; show the right
// frames framed differently (a reposition the list lost, solved from the reference as scale, rotation and position,
// keyed where it moves); or match nothing near. Where the sequence has nothing and the reference a picture, a shot is
// missing. Grades are not counted (each picture is normalised), and burnt-in timecode and other overlays the reference
// carries are masked: what stays the same across its shots.
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "core/Model.h"
#include "media/Image.h"

namespace montage {

enum class ConformVerdict { Matches, Reframed, Slipped, OtherTake, NoMatch, Missing };
// "Matches", "Reframed", "Slipped", "Other take", "No match", "Missing"
const char* conformVerdictName(ConformVerdict v);

// A reposition at one frame of a shot (clip-local frame `at`), in the Transform's own terms.
struct ConformKey {
    FrameTime at = 0;
    double posX = 0, posY = 0, scale = 100, rotation = 0;  // pixels, percent, degrees
};

// A take the reference may show instead of the shot's own, found by its picture among all the project's movies (its
// scene or none): where its frames would start (as Clip::sourceIn), how alike, whether that held at the shot's other
// frames (`verified`), and the Transform it then needs.
struct ConformTake {
    Id media = 0;
    double sourceIn = 0;
    double score = 0;
    bool verified = false;
    std::vector<ConformKey> keys;
};

struct ConformShot {
    Id clip = 0;                      // 0: Missing
    FrameTime start = 0, length = 0;  // the part of the timeline where it is the picture on top (Missing: the gap)
    ConformVerdict verdict = ConformVerdict::NoMatch;
    double score = 0;                 // 0..1: how alike the reference and the shot (as fixed) are
    FrameTime slip = 0;               // Slipped: the frames to slip it by (as edit::slip takes them: at the clip's head speed)
    Id media = 0;                     // OtherTake: the take the reference shows
    double sourceIn = 0;              // OtherTake: where the clip starts in it (sequence frames, as Clip::sourceIn)
    std::vector<ConformKey> keys;     // the Transform it needs (one key: still; more: it moves); also with a slip or take
    // OtherTake and NoMatch: the project's takes nearest the reference's picture, best first (those that held first);
    // an OtherTake's is the first. useTake puts another in its place.
    std::vector<ConformTake> takes;
    std::string details;              // e.g. "scale 112.0 %, rotation 1.5°, position (40, -20)", "3 frames late"
    // The shot to be put right with takes[i] (as OtherTake, with that take's place and Transform); false if no such take.
    bool useTake(size_t i);
    bool fixable() const {
        return (verdict == ConformVerdict::Reframed && !keys.empty()) || (verdict == ConformVerdict::Slipped && slip) ||
               verdict == ConformVerdict::OtherTake;
    }
};

struct ConformOptions {
    FrameTime referenceStart = 0;  // the timeline frame the reference's first frame shows
    int analysisWidth = 640;       // pictures are compared at most this wide
    int slipRange = 0;             // frames searched either side for a slip (0: two seconds)
    int keyEvery = 12;             // frames between the samples a moving reposition is keyed from
    double matchScore = 0.8;       // the likeness a shot needs to count as the same frames
};

using ConformProgress = std::function<void(double fraction)>;

// Each shot of `seq` (each stretch where one clip from media is the picture on top) against `reference` (a video
// media item of `p`), and the gaps where the reference has a picture, in time order. Empty with `error` set when the
// reference cannot be read.
std::vector<ConformShot> conformCheck(const Project& p, const Sequence& seq, Id reference, const ConformOptions& options = {},
                                      const ConformProgress& progress = {}, const std::atomic<bool>* cancel = nullptr,
                                      std::string* error = nullptr);

// Transform matching: each shot's position, scale and rotation found by matching its picture to the reference at its
// own place in the sequence (keyed where it moves), however little it differs from the clip's Transform; only the
// shots of `clips` (empty: every shot). Reframed: the Transform it needs (applyConformFix sets it); Matches: placed as
// the reference has it already; NoMatch: not in the reference there ("not found in the reference"), left as it is.
std::vector<ConformShot> matchTransforms(const Project& p, const Sequence& seq, Id reference, const std::vector<Id>& clips = {},
                                         const ConformOptions& options = {}, const ConformProgress& progress = {},
                                         const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// Puts right what a shot's check found (its Transform keyed, its source slipped, or the other take put in, with its
// linked sound); false, changing nothing, when there is nothing to fix, the clip is gone or on a locked track, or the
// fix does not fit (the slip or the take runs past its media).
bool applyConformFix(Project& p, Sequence& seq, const ConformShot& shot);

// The reference played in step with the sequence in the viewer: beside the picture as a wipe, or their difference.
enum class ConformViewMode { Off, Wipe, Difference };
struct ConformView {
    ConformViewMode mode = ConformViewMode::Off;
    Id sequence = 0;               // the sequence it is laid against (others are shown as they are)
    Id reference = 0;              // a movie of the project
    FrameTime referenceStart = 0;  // the sequence frame its first frame belongs at
    bool operator==(const ConformView& o) const {
        return mode == o.mode && sequence == o.sequence && reference == o.reference && referenceStart == o.referenceStart;
    }
    bool operator!=(const ConformView& o) const { return !(*this == o); }
    bool on() const { return mode != ConformViewMode::Off && reference != 0; }
};
// The reference's frame that belongs at sequence frame `t` (frame t - referenceStart of it, at the sequence's rate),
// fitted into w x h as the Source monitor shows media (Rec.709); black before its start, past its end or when it is
// not in the project.
Image conformReferenceFrame(const Project& p, const Sequence& seq, const ConformView& view, FrameTime t, int w, int h);
// The difference view: where the picture and the reference differ, brightened (twice the difference of each channel,
// as the stereo difference view shows it); black where they agree. Sizes differ: the reference is sampled to the
// picture's.
void conformDifference(Image& picture, const Image& reference);
// The wipe as one picture: the reference left of `split` (0..1 of the width), the picture right of it.
void conformWipe(Image& picture, const Image& reference, double split);

}  // namespace montage
