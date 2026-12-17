// Montage — shots in a live feed and how hard each is to code, for live rungs set per shot (LiveSettings::perShot).
//
// A shot starts where the picture changes all at once: each picture is reduced to a small luma picture and three
// histograms (Y, Cb, Cr), and a change well above the recent level of change between pictures, and above a floor, is
// a shot change (the rule render/Analysis detectSceneCuts finds cuts in files by), no sooner than `minShotSeconds`
// after the last. A shot's difficulty is what a small encoder at one constant quality (H.264, a fixed CRF, on the
// picture made 256 wide) spends on its pictures: the bits a picture between its keyframes, the shot's mean so far
// (at its start, the keyframe's bits by the recording's ratio of the two). The feed's difficulty is the mean of
// every picture's, by time, over the last minutes (an exponential mean, `memorySeconds`). A rung set per shot is given
// its bit rate times the shot's difficulty over the feed's (clamped to `lowest`..`highest`): a harder shot more bits
// at the same rung, an easier one fewer, and over the feed about the rung's rate.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

extern "C" {
struct AVFrame;
}

namespace montage {

struct LiveShotSettings {
    double minShotSeconds = 1;
    double sensitivity = 0.5;     // 0 (strict) .. 1, as detectSceneCuts'
    double memorySeconds = 300;
    double lowest = 0.5, highest = 1.5;
    int probeCrf = 26;
};

class LiveShotMeter {
public:
    LiveShotMeter();
    ~LiveShotMeter();
    LiveShotMeter(const LiveShotMeter&) = delete;
    LiveShotMeter& operator=(const LiveShotMeter&) = delete;

    bool open(int fpsNum, int fpsDen, const LiveShotSettings& s = {}, std::string* error = nullptr);
    // The next picture (any size and format swscale takes). True when it starts a shot (the first picture does).
    bool add(const AVFrame* picture, std::string* error = nullptr);
    // The shot's difficulty so far, the feed's, and the rate a rung is given for the shot (times its bit rate).
    double shotDifficulty() const;
    double feedDifficulty() const;
    double multiplier() const;
    int64_t pictures() const;
    int64_t shots() const;
    int64_t shotStart() const;   // the shot's first picture (from the first, 0)

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

}  // namespace montage
