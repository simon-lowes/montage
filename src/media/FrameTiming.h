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
    double length = 0;       // seconds from the file's start to its last frame's (or sound's) end; 0 = not read that far
};

// From the times between frames (seconds, as shown, in order; the last frame's own length left out), what the header says
// of the rate, and the size of the file's clock tick. For the tests, and readFrameTiming.
FrameTiming frameTimingFrom(const std::vector<double>& between, Rational stated, double tick);

// The timing of `stream` of the file `fmt` has open (left as it was found: a file without a table of its frames is opened
// again by `path`). Kept for as long as the file is the same, so opening it again costs nothing. `whole` reads a file that
// does not say how long it is to its end.
FrameTiming readFrameTiming(AVFormatContext* fmt, int stream, const std::string& path, bool whole);

// The rate the decoder (media/Decoder.h) takes `stream` of `fmt` to run at: the header's where it can be believed, else
// readFrameTiming's.
Rational decodingRate(AVFormatContext* fmt, int stream, const std::string& path);

// How long before its own time a frame may be shown so each is shown nearest it (MediaItem::frameLead): the decoder shows
// a frame from a quarter of a frame before its time, which is right for frames that come on the rate's own beat and shows
// others up to three quarters of a frame late. `offset` is when the first picture comes after the file's start, in
// frames of `rate`. 0 for a steady clip whose pictures are on the beat.
double frameLeadFor(Rational rate, Rational decoded, bool variable, double offset);

// The moment to ask the decoder for (MediaPool::videoFrame), to show the media's picture `seconds` into it, read from
// `path`: the file's, or its proxy (whose frames are on the beat already).
double pictureMoment(const MediaItem& m, const std::string& path, double seconds);

// A variable clip's slowest and fastest rate as written for people: whole numbers as they are, slow ones to a decimal
// place ("24", "0.5"). False (and nothing written) for a steady one.
bool variableRateText(const MediaItem& m, std::string& slowest, std::string& fastest);

}  // namespace montage
