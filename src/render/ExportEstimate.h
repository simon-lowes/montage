// Montage — what an export will come to, said before it is made: how large its file is likely to be, and, while it is
// made, how long is left when its parts take unlike times.
#pragma once

#include <cstdint>
#include <vector>

#include "core/Model.h"
#include "render/Exporter.h"

namespace montage {

// How large an export's file is likely to be. Where the codec's rate is fixed (uncompressed pictures, DNxHR, XDCAM,
// AVC-Intra, JPEG XS, a stated constant rate, PCM sound) the size follows from the settings and is `exact`, within a
// percent or so. Where the pictures decide it (a quality is asked for: H.264, HEVC, AV1..., lossless pictures,
// ProRes, which holds them under a rate) it is a guess from what such pictures usually come to, and `low` to `high`
// say how far simple and busy pictures may take it.
struct ExportSize {
    double bytes = 0;
    double low = 0, high = 0;
    bool exact = false;
    double seconds = 0;  // of programme, as delivered
    // Once `written` bytes hold `done` seconds of the programme: what the whole will come to at the rate seen so far, the
    // guess counting for less the more is written.
    double corrected(double written, double done) const;
};
// The export's range is s.in to s.out (all of the sequence when not set). Zero for an empty range.
ExportSize estimateExportSize(const Sequence& seq, const ExportSettings& s);

// How long an export has left. Its parts take unlike times: a stretch with ten layers and effects takes many times what
// a single clip does, so the time so far says little about the time to come. Each stretch between two edits is weighed
// by what is in it before it starts and timed once it is reached: what is left of it is counted at its own speed, and
// the stretches to come by their weight at the speed seen so far. An export that goes through its range more than once
// (measured first, or coded in two passes) has its later passes counted by the share they take, and in each what the pass
// before took over a stretch stands for its weight.
class ExportTimeLeft {
public:
    void start(const Project& p, const Sequence& seq, FrameTime in, FrameTime out);
    // The export's progress (0 to 1) and frame, `seconds` after it started.
    void at(double fraction, FrameTime frame, double seconds);
    // The seconds left; less than 0 while too little is known.
    double left() const;

    struct Stretch {
        FrameTime start = 0, end = 0;
        double weight = 1;     // a frame of it, against a plain one
        double seconds = 0;    // measured
        double frames = 0;     // measured
        double before = 0;     // a frame of it in the pass before, in seconds
    };
    const std::vector<Stretch>& stretches() const { return stretches_; }

private:
    double frameCost(const Stretch& s) const;

    std::vector<Stretch> stretches_;
    FrameTime in_ = 0, out_ = 0;
    double passFrom_ = 0;       // the fraction this pass over the range started at
    double passShare_ = 1;      // and how much of the whole it is
    double fraction_ = 0, seconds_ = 0;
    FrameTime frame_ = -1;      // the last frame told, in this pass
};

// How heavy a frame of the sequence is to make at `t`, against one plain clip's: its layers, their effects and grades.
double exportFrameWeight(const Project& p, const Sequence& seq, FrameTime t);

}  // namespace montage
