// In-memory store of small video frames and decoded sound handed in by the browser page.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace montage::web {

constexpr int kFrameW = 64, kFrameH = 36;  // = media/Analysis.cpp kW, kH
constexpr int kSoundRate = 48000;          // stereo, interleaved float

struct PictureEntry {
    bool hasFacts = false;
    double duration = 0;
    double fps = 0;
    bool still = false;
    int width = kFrameW;
    int height = kFrameH;
    std::vector<double> times;
    std::vector<uint8_t> rgba;  // times.size() * kFrameW * kFrameH * 4
};

// Frames arrive in time order, RGBA8, kFrameW x kFrameH each.
void addFrames(const std::string& path, const std::vector<double>& times, const uint8_t* rgba, size_t count);
void setPictureFacts(const std::string& path, double duration, double fps, bool still, int width = kFrameW, int height = kFrameH);
void setSound(const std::string& path, std::vector<float> stereo48k);
void keepFramesEvery(const std::string& path, double seconds);  // after analysis: drop to one per `seconds`
void forget(const std::string& path);
size_t bytesHeld();

const PictureEntry* findPictures(const std::string& path);
const std::vector<float>* findSound(const std::string& path);

}  // namespace montage::web
