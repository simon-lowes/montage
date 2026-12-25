// Montage — when a video file's frames are shown, as the file itself says: phones, screen recorders and drones do not
// keep a steady rate (a phone's frames wander about 30 a second and fall to 24 in the dark; a screen recording has a frame
// only when something moves), and what their headers say of the rate is then an average, or a number of no use
// (58.73, 120, 1000). Read from the frame times, a sample of them where the file has no table of them:
//  - the rate to count such a clip in: the standard one its frames come at when they come fastest and keep to it, so no
//    frame of it is lost (59.94 for a clip that averages 58.73);
//  - whether it varies, and between which rates;
//  - how long the file is, where its header does not say (a browser's recording, a stream saved as it came).
#pragma once

#include <string>
#include <vector>

#include "core/Model.h"

struct AVFormatContext;

namespace montage {

struct FrameTiming {
    Rational rate{0, 1};     // the rate to count it in; invalid when the frames say nothing the header does not
    bool variable = false;
    double slowest = 0, fastest = 0;  // a variable clip's frames a second, at its slowest and its fastest
};

// From the times between frames (seconds, as shown, in order; the last frame's own length left out), what the header says
// of the rate, and the size of the file's clock tick. For the tests, and readFrameTiming.
FrameTiming frameTimingFrom(const std::vector<double>& between, Rational stated, double tick);

// The timing of `stream` of the file `fmt` has open (left as it was found: a file without a table of its frames is opened
// again by `path`). Kept for as long as the file is the same, or has only grown past what was read of it, so opening it
// again costs nothing.
FrameTiming readFrameTiming(AVFormatContext* fmt, int stream, const std::string& path);

// How long a file is whose header does not say (a recording cut off, a browser's, one still being made), in seconds from
// its start (`fmt` has it open): from the times in its last few megabytes, never more than its last 64. 0 when they do
// not say either.
double lengthFromItsEnd(const AVFormatContext* fmt, const std::string& path);

// How long before its own time a frame may be shown so each is shown nearest it (MediaItem::frameLead): the decoder shows
// a frame from a quarter of a frame before its time, a frame of the rate its header states (`stated`). That is right for
// frames that come on the rate's own beat; it shows others up to three quarters of a frame late, and any of them early or
// late where the header's rate is an average, or no rate at all. `offset` is when the first picture comes after the file's
// start, in frames of `rate`. 0 for a steady clip whose header is right and whose pictures are on the beat.
double frameLeadFor(Rational rate, Rational stated, bool variable, double offset);

// The moment to ask the decoder for (MediaPool::videoFrame, VideoDecoder::frameAt), to show the media's picture `seconds`
// into it, read from `path`: the file's, or its proxy (whose frames are on the beat already). It can come before 0, for
// the decoder's own quarter of a frame to be taken off.
double pictureMoment(const MediaItem& m, const std::string& path, double seconds);

// The moment to ask for frame `frame` of the media, counted at its rate: for the frames beside the one shown (motion
// between them, noise averaged over them), and for what is measured frame by frame and looked up by frame again.
double frameMoment(const MediaItem& m, const std::string& path, double frame);

// The frames of a file for the analysers, whose results are looked up by the frame or moment the picture shows them at:
// a media item's own frames, counted at its rate and asked for as the picture asks for them. A plain path is read as its
// header says (a steady file, or one no project holds).
struct FramesOf {
    FramesOf(std::string file) : path(std::move(file)) {}
    FramesOf(const char* file) : path(file) {}
    FramesOf(const MediaItem& m) : FramesOf(m, m.path) {}
    FramesOf(const MediaItem& m, std::string file);  // `file` read for the item: its own, a proxy or one eye of it
    std::string path;
    double fps = 0;   // 0: the decoder's
    double lead = 0;  // MediaItem::frameLead
    double rate(double decoded) const { return fps > 0 ? fps : decoded > 0 ? decoded : 25; }
    double at(double seconds) const { return seconds + lead; }  // (what the picture shows `seconds` in)
    double frame(double i, double rate) const { return lead != 0 ? i / rate + lead : (i + 0.25) / rate; }
};

// A variable clip's slowest and fastest rate as written for people: whole numbers as they are, slow ones to a decimal
// place ("24", "0.5"). False (and nothing written) for a steady one.
bool variableRateText(const MediaItem& m, std::string& slowest, std::string& fastest);

}  // namespace montage
