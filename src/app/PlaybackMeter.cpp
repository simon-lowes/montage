#include "PlaybackMeter.h"

#include <algorithm>

namespace montage {

void PlaybackMeter::start(FrameTime at) {
    *this = {};
    last_ = at;
}

bool PlaybackMeter::advanced(FrameTime from, FrameTime to) {
    const bool missed = waiting_;
    due_ += int(to > from ? to - from : 1);
    waiting_ = last_ != to;
    if (!waiting_) ++onTime_;  // (stood on: up already)
    return missed;
}

void PlaybackMeter::arrived(FrameTime frame, FrameTime playhead) {
    if (frame == last_) return;  // (drawn again, after an edit)
    last_ = frame;
    if (due_ == 0) return;  // (the frame it starts from)
    if (frame != playhead) {
        ++late_;
    } else if (waiting_) {
        ++onTime_;
        waiting_ = false;
    }
}

int PlaybackMeter::skipped() const { return std::max(0, due_ - onTime_ - late_ - (waiting_ ? 1 : 0)); }

void AutomaticScale::start() {
    settle_ = 500;
    seen_ = quiet_ = 0;
    frames_ = missed_ = 0;
    sinceUp_ = -1;
    costBefore_ = held_ = 0;
}

void AutomaticScale::change(double scale, double cost, bool down) {
    scale_ = scale;
    settle_ = 500;
    quiet_ = 0;
    sinceUp_ = down ? -1 : 0;
    costBefore_ = down ? cost : 0;
}

bool AutomaticScale::frame(bool missed, double cost, double lasts) {
    if (sinceUp_ >= 0) sinceUp_ += lasts;
    held_ = std::max(0.0, held_ - lasts);
    if (settle_ > 0) {
        settle_ -= lasts;
        return false;
    }
    if (cost < 0) {
        // (one frame takes longer than all this: judged once it is there)
        seen_ = 0;
        frames_ = missed_ = 0;
        return false;
    }
    seen_ += lasts;
    ++frames_;
    missed_ += missed;
    if (seen_ < 500) return false;
    // Half a second judged: more than one frame in ten missed is too many, if it is the drawing that takes the time (not
    // the computer busy with something else for a moment).
    const bool behind = missed_ > 1 && missed_ * 10 > frames_ && cost > lasts * 0.6;
    const bool none = missed_ == 0;
    const double judged = seen_;
    seen_ = 0;
    frames_ = missed_ = 0;
    if (behind) {
        quiet_ = 0;
        // Lower did not make it quicker (what takes the time is not the number of pixels): back, and it stays.
        if (costBefore_ > 0 && cost > costBefore_ * 0.85 && scale_ < most_) {
            change(scale_ * 2, cost, false);
            sinceUp_ = -1;
            held_ = 60000;
            return true;
        }
        if (held_ > 0 || scale_ <= kLeast) return false;
        if (sinceUp_ >= 0 && sinceUp_ < 5000) calm_ = std::min(calm_ * 2, 64000.0);  // (more was too much)
        change(scale_ / 2, cost, true);
        return true;
    }
    quiet_ = none ? quiet_ + judged : 0;
    costBefore_ = 0;
    if (quiet_ >= 60000) calm_ = 4000;
    // Time to spare for a while: twice the size each way is up to four times the work, most of it in the picture.
    if (quiet_ >= calm_ && scale_ * 2 <= most_ && cost * 3 < lasts * 0.8) {
        change(scale_ * 2, cost, false);
        return true;
    }
    return false;
}

}  // namespace montage
