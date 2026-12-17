// Montage — 2:3 pulldown removed: video made from 23.976 or 24 frame pictures by spreading each four over five frames (fields A A, B B B,
// C C, D D D, so the frames are A A, B B, B C, C D, D D) woven back into those four, field for field, so they play as
// they were shot with no combed or repeated frames. The other cadences come apart the same way (core/Interpretation.h
// PulldownCadence): 2:3:3:2 and 2:2:2:4 (four pictures in five frames too), and Euro pulldown (24 frame film carried as
// 25 frame video, a field repeated twice in 25 frames), each picture taken whole from a frame that holds both its
// fields, or woven from the two frames it straddles.
// The cadence is read from the fields themselves (detectPulldown), stretch by stretch: each frame's own two fields and
// its first field with the frame before's second are compared for combing, and fields repeated from the frame before
// are found, so an edit made in the video after the pulldown, which breaks the cadence, starts a new stretch where it
// falls. Frames at such a break that lost one of their fields are made from the other (its lines doubled), as an
// online editor's pulldown removal makes them.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/Interpretation.h"

struct AVFrame;

namespace montage {

// One frame with the pulldown removed: the file frames its first and second fields come from (-1: missing, made from
// the other), and which field is first.
struct PulldownFrame {
    int64_t first = -1, second = -1;
    bool topFirst = true;
    bool operator==(const PulldownFrame&) const = default;
};

// The frames a file of `fileFrames` frames gives with its cadence `stretches` removed, in order.
std::vector<PulldownFrame> pulldownFrames(const std::vector<PulldownStretch>& stretches, int64_t fileFrames);

// The frames of a file with its cadence removed, each found by the time it is shown: a stretch's frames keep time with
// the file from the frame it starts at, as its cadence places them (an edit that broke the cadence cut the picture
// there, so the frames after it are not a frame late for each break).
struct PulldownMap {
    std::vector<PulldownFrame> frames;
    struct Stretch {
        int64_t fileStart = 0;  // the file frame it starts at
        int64_t first = 0;      // its first frame in `frames`, and how many it has
        int64_t count = 0;
        double origin = 0;      // where its cadence's pictures start, in pictures from the file's start (four in five frames)
    };
    std::vector<Stretch> stretches;
    double ratio = 0.8;  // pictures to a file frame (24 / 25 for Euro pulldown)
    // The frame shown at file frame position `fileFrame` (the time times the file's rate); -1 when there are none.
    int64_t frameAt(double fileFrame) const;
    // Where frame `n` starts being shown, as a file frame position.
    double startOf(int64_t n) const;
};
PulldownMap pulldownMap(const std::vector<PulldownStretch>& stretches, int64_t fileFrames);

// A cadence of one stretch, the file starting at `position` (0 A A, 1 B B, 2 B C, 3 C D), as an Interpretation's
// pulldown value: Interpret Footage's "starting on A" to "D".
std::string pulldownStartingAt(int position, bool topFirst, PulldownCadence cadence = PulldownCadence::TwoThree);
// The cadence a pulldown value removes (its first stretch's; 2:3 for none).
PulldownCadence pulldownCadenceOf(const std::string& pulldown);

// The rate a file plays at with its pulldown removed: four fifths of its own (29.97 to 23.976, 30 to 24), or with
// Euro pulldown 24 from 25.
Rational pulldownRate(Rational fileFps, PulldownCadence cadence = PulldownCadence::TwoThree);
// Whether a file at this rate can have the cadence removed (29.97 or 30 frames a second; Euro pulldown 25).
bool pulldownRateValid(Rational fileFps, PulldownCadence cadence = PulldownCadence::TwoThree);
// The file's own rate, from the rate it plays at with its pulldown removed (23.976 to 29.97, 24 to 30; Euro 24 to 25).
Rational pulldownFileRate(Rational removedFps, PulldownCadence cadence = PulldownCadence::TwoThree);
// Whether the video at `path` (a file path) says its top field is first: true unless it says the bottom one is.
bool fileTopFieldFirst(const std::string& path);

// The cadence of the video at `path` (a file path, without an interpretation), found from its fields: its stretches,
// a break wherever an edit made after the pulldown changed it, each stretch 2:3, 2:3:3:2 or 2:2:2:4 in a 29.97 or 30
// frame file, Euro pulldown in a 25 frame one. Stretches of video with no pulldown in it are given as such (position
// -1); a 2:2:2:4 stretch's field order (its fields never mix two pictures, so they do not show it) is the file's.
// False (with `error`) when it cannot be read, is cancelled, or has no pulldown in it at all.
bool detectPulldown(const std::string& path, std::vector<PulldownStretch>& out, const std::function<void(double)>& progress = {},
                    const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// A progressive frame woven from `first`'s first field and `second`'s second (both of the same size and format, a
// planar or packed YUV or RGB format FFmpeg decodes to); either may be null, when the frame is made from the other
// field alone, each missing line the average of the lines above and below it. Null when it cannot be made.
AVFrame* weaveFields(const AVFrame* first, const AVFrame* second, bool topFirst);

}  // namespace montage
