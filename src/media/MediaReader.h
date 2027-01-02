// Montage — media-reading seam for the analyses and recipes that inspect footage themselves.
// Native builds read through FFmpeg (VideoDecoder / decodeAudio*); the browser build serves frames and samples handed in
// by the page.
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Decoder.h"

namespace montage::reading {

// A file's pictures, for the analyses and recipes that look at footage themselves. Not thread safe.
class Pictures {
public:
    virtual ~Pictures() = default;
    virtual double duration() const = 0;  // seconds
    virtual double fps() const = 0;       // as VideoDecoder::fps()
    virtual bool still() const = 0;
    virtual int displayWidth() const = 0;
    virtual int displayHeight() const = 0;
    virtual Frame16Ptr frameAt(double t, int width, int height) = 0;  // null: none there
};

std::unique_ptr<Pictures> openPictures(const std::string& path, std::string* error = nullptr);

AudioBufferPtr sound(const std::string& path, int sampleRate, std::string* error = nullptr,
                     const std::atomic<bool>* cancel = nullptr, const std::vector<int>& channels = {});

bool soundStereoBlocks(const std::string& path, int sampleRate, size_t block,
                       const std::function<bool(const std::vector<float>& stereo)>& sink,
                       std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr);

}  // namespace montage::reading
