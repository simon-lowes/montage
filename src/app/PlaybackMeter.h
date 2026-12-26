// Montage — how playback keeps up: the frames due while it plays, and of them those shown in their time, shown late and
// never shown; and the playback resolution "Automatic" picks from it: lower while frames are late because drawing them
// takes too long, higher again once there is time to spare.
#pragma once

#include "core/Model.h"

namespace montage {

class PlaybackMeter {
public:
    void start(FrameTime at);  // playing from frame `at`, which is showing
    // The playhead goes from frame `from` to `to` (a loop's jump back counts as one frame). Returns whether `from` had
    // not been shown by then.
    bool advanced(FrameTime from, FrameTime to);
    void arrived(FrameTime frame, FrameTime playhead);  // a picture put up while the playhead is there

    int due() const { return due_; }
    int onTime() const { return onTime_; }
    int late() const { return late_; }
    int skipped() const;  // (the frame now due is not one of them yet)

private:
    int due_ = 0, onTime_ = 0, late_ = 0;
    FrameTime last_ = -1;   // the frame shown last
    bool waiting_ = false;  // the frame now due is not up yet
};

class AutomaticScale {
public:
    static constexpr double kLeast = 0.125;

    double scale() const { return scale_; }
    // The resolution above which the monitor has no pixels to show more: it goes no higher.
    void setMost(double most) {
        most_ = most;
        scale_ = scale_ > most ? most : scale_;
    }
    // Playing begins: the first half second, while files are opened, is not judged.
    void start();
    // Each frame that was due: whether it was missed, how long drawing one takes and how long one lasts (both in
    // milliseconds; -1 while none has been drawn at this resolution). True when the resolution changed.
    bool frame(bool missed, double cost, double lasts);

private:
    void change(double scale, double cost, bool down);

    double scale_ = 0.5, most_ = 1;
    double settle_ = 500;        // milliseconds still not judged (playing begun, or the resolution changed)
    double seen_ = 0;            // of the half second being judged
    int frames_ = 0, missed_ = 0;
    double quiet_ = 0;           // milliseconds with no frame missed
    double calm_ = 4000;         // how long that must be before more is tried: longer each time more was too much
    double sinceUp_ = -1;        // milliseconds since it went up (-1: it did not, or long ago)
    double costBefore_ = 0;      // of a frame, before it last went down (0: it did not)
    double held_ = 0;            // milliseconds it stays, going lower having been no use
};

}  // namespace montage
