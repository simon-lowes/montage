// Browser implementation of the media-reading seam, backed by WebMedia.
#include "media/MediaReader.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "Resample.h"
#include "WebMedia.h"

namespace montage::reading {

namespace {

Frame16Ptr frameFromRgba(const uint8_t* src, int srcW, int srcH, int dstW, int dstH, double pts) {
    auto out = std::make_shared<Frame16>();
    const int w = dstW > 0 ? dstW : srcW;
    const int h = dstH > 0 ? dstH : srcH;
    out->width = w;
    out->height = h;
    out->pts = pts;
    out->px.resize(size_t(w) * size_t(h) * 4);
    if (w == srcW && h == srcH) {
        const size_t n = size_t(w) * size_t(h) * 4;
        for (size_t i = 0; i < n; ++i) out->px[i] = uint16_t(src[i]) * 257u;
        return out;
    }
    // Bilinear resize (area-weighted for exact downsizes of uniform frames stays exact).
    for (int y = 0; y < h; ++y) {
        const double sy = (double(y) + 0.5) * double(srcH) / double(h) - 0.5;
        const int y0 = std::clamp(int(std::floor(sy)), 0, srcH - 1);
        const int y1 = std::min(y0 + 1, srcH - 1);
        const double fy = std::clamp(sy - y0, 0.0, 1.0);
        for (int x = 0; x < w; ++x) {
            const double sx = (double(x) + 0.5) * double(srcW) / double(w) - 0.5;
            const int x0 = std::clamp(int(std::floor(sx)), 0, srcW - 1);
            const int x1 = std::min(x0 + 1, srcW - 1);
            const double fx = std::clamp(sx - x0, 0.0, 1.0);
            const size_t di = (size_t(y) * size_t(w) + size_t(x)) * 4;
            for (int c = 0; c < 4; ++c) {
                const double p00 = src[(size_t(y0) * size_t(srcW) + size_t(x0)) * 4 + size_t(c)];
                const double p10 = src[(size_t(y0) * size_t(srcW) + size_t(x1)) * 4 + size_t(c)];
                const double p01 = src[(size_t(y1) * size_t(srcW) + size_t(x0)) * 4 + size_t(c)];
                const double p11 = src[(size_t(y1) * size_t(srcW) + size_t(x1)) * 4 + size_t(c)];
                const double top = p00 + (p10 - p00) * fx;
                const double bot = p01 + (p11 - p01) * fx;
                const double v = top + (bot - top) * fy;
                out->px[di + size_t(c)] = uint16_t(std::clamp(int(std::lround(v)), 0, 255)) * 257u;
            }
        }
    }
    return out;
}

class StoredPictures final : public Pictures {
public:
    explicit StoredPictures(const web::PictureEntry& entry) : entry_(entry) {}
    double duration() const override { return entry_.duration; }
    double fps() const override { return entry_.fps; }
    bool still() const override { return entry_.still; }
    int displayWidth() const override { return entry_.width; }
    int displayHeight() const override { return entry_.height; }
    Frame16Ptr frameAt(double t, int width, int height) override {
        if (entry_.times.empty()) return nullptr;
        size_t idx = 0;
        if (!entry_.still && entry_.times.size() > 1) {
            auto it = std::lower_bound(entry_.times.begin(), entry_.times.end(), t);
            if (it == entry_.times.end()) {
                idx = entry_.times.size() - 1;
            } else if (it == entry_.times.begin()) {
                idx = 0;
            } else {
                const size_t hi = size_t(it - entry_.times.begin());
                const size_t lo = hi - 1;
                idx = (t - entry_.times[lo] <= entry_.times[hi] - t) ? lo : hi;
            }
        }
        const size_t off = idx * size_t(web::kFrameW) * size_t(web::kFrameH) * 4;
        return frameFromRgba(entry_.rgba.data() + off, web::kFrameW, web::kFrameH, width, height, entry_.times[idx]);
    }

private:
    const web::PictureEntry& entry_;
};

}  // namespace

std::unique_ptr<Pictures> openPictures(const std::string& path, std::string* error) {
    const web::PictureEntry* entry = web::findPictures(path);
    if (!entry) {
        if (error) *error = "Its pictures are not ready";
        return nullptr;
    }
    return std::make_unique<StoredPictures>(*entry);
}

AudioBufferPtr sound(const std::string& path, int sampleRate, std::string* error,
                     const std::atomic<bool>* cancel, const std::vector<int>& channels) {
    if (cancel && cancel->load()) return nullptr;
    const std::vector<float>* raw = web::findSound(path);
    if (!raw) {
        if (error) *error = "Its sound is not ready";
        return nullptr;
    }
    auto buf = std::make_shared<AudioBuffer>();
    buf->sampleRate = sampleRate;
    if (channels.size() == 1) {
        const size_t inFrames = raw->size() / 2;
        std::vector<float> mono(inFrames);
        const float* src = raw->data();
        for (size_t i = 0; i < inFrames; ++i) mono[i] = 0.5f * (src[i * 2] + src[i * 2 + 1]);
        buf->channels = 1;
        buf->samples = web::resample(mono, 1, web::kSoundRate, sampleRate);
    } else {
        buf->channels = 2;
        buf->samples = web::resample(*raw, 2, web::kSoundRate, sampleRate);
    }
    return buf;
}

bool soundStereoBlocks(const std::string& path, int sampleRate, size_t block,
                       const std::function<bool(const std::vector<float>& stereo)>& sink,
                       std::string* error, const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) return false;
    const std::vector<float>* raw = web::findSound(path);
    if (!raw) {
        if (error) *error = "Its sound is not ready";
        return false;
    }
    const std::vector<float> stereo = web::resample(*raw, 2, web::kSoundRate, sampleRate);
    const size_t totalFrames = stereo.size() / 2;
    const size_t step = std::max<size_t>(1, block);
    std::vector<float> chunk;
    for (size_t off = 0; off < totalFrames; off += step) {
        if (cancel && cancel->load()) return false;
        const size_t count = std::min(step, totalFrames - off);
        chunk.assign(stereo.begin() + ptrdiff_t(off * 2), stereo.begin() + ptrdiff_t((off + count) * 2));
        if (!sink(chunk)) break;
    }
    return true;
}

}  // namespace montage::reading
