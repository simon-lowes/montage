#include "WebMedia.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace montage::web {

namespace {

constexpr size_t kFrameBytes = size_t(kFrameW) * size_t(kFrameH) * 4;

struct MediaData {
    PictureEntry pictures;
    std::vector<float> sound;
};

std::unordered_map<std::string, MediaData>& store() {
    static std::unordered_map<std::string, MediaData> map;
    return map;
}

}  // namespace

void setPictureFacts(const std::string& path, double duration, double fps, bool still, int width, int height) {
    PictureEntry& e = store()[path].pictures;
    e.hasFacts = true;
    e.duration = duration;
    e.fps = fps;
    e.still = still;
    e.width = width > 0 ? width : kFrameW;
    e.height = height > 0 ? height : kFrameH;
}

void addFrames(const std::string& path, const std::vector<double>& times, const uint8_t* rgba, size_t count) {
    if (count == 0 || !rgba) return;
    const size_t n = std::min(count, times.size());
    PictureEntry& e = store()[path].pictures;
    e.times.reserve(e.times.size() + n);
    e.times.insert(e.times.end(), times.begin(), times.begin() + ptrdiff_t(n));
    const size_t addBytes = n * kFrameBytes;
    const size_t oldSize = e.rgba.size();
    e.rgba.resize(oldSize + addBytes);
    std::memcpy(e.rgba.data() + oldSize, rgba, addBytes);
}

void setSound(const std::string& path, std::vector<float> stereo48k) {
    store()[path].sound = std::move(stereo48k);
}

void keepFramesEvery(const std::string& path, double seconds) {
    auto it = store().find(path);
    if (it == store().end() || seconds <= 0.0) return;
    PictureEntry& e = it->second.pictures;
    if (e.times.empty()) return;
    std::vector<double> keptTimes;
    std::vector<uint8_t> keptRgba;
    double nextKeep = e.times.front();
    for (size_t i = 0; i < e.times.size(); ++i) {
        const double t = e.times[i];
        if (t + 1e-9 < nextKeep) continue;
        keptTimes.push_back(t);
        const size_t off = i * kFrameBytes;
        keptRgba.insert(keptRgba.end(), e.rgba.begin() + ptrdiff_t(off), e.rgba.begin() + ptrdiff_t(off + kFrameBytes));
        while (nextKeep <= t + 1e-9) nextKeep += seconds;
    }
    e.times = std::move(keptTimes);
    e.rgba = std::move(keptRgba);
}

void forget(const std::string& path) {
    store().erase(path);
}

size_t bytesHeld() {
    size_t total = 0;
    for (const auto& [_, data] : store()) {
        total += data.pictures.rgba.size();
        total += data.sound.size() * sizeof(float);
    }
    return total;
}

const PictureEntry* findPictures(const std::string& path) {
    auto it = store().find(path);
    if (it == store().end() || !it->second.pictures.hasFacts) return nullptr;
    return &it->second.pictures;
}

const std::vector<float>* findSound(const std::string& path) {
    auto it = store().find(path);
    if (it == store().end() || it->second.sound.empty()) return nullptr;
    return &it->second.sound;
}

}  // namespace montage::web
