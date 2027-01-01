// Montage — native (FFmpeg) implementation of the media-reading seam.
#include "MediaReader.h"

namespace montage::reading {

namespace {

class DecoderPictures final : public Pictures {
public:
    bool open(const std::string& path, std::string* error) { return dec_.open(path, error); }
    double duration() const override { return dec_.duration(); }
    double fps() const override { return dec_.fps(); }
    bool still() const override { return dec_.isStill(); }
    int displayWidth() const override { return dec_.displayWidth(); }
    int displayHeight() const override { return dec_.displayHeight(); }
    Frame16Ptr frameAt(double t, int width, int height) override { return dec_.frameAt(t, width, height, false, false); }

private:
    VideoDecoder dec_;
};

}  // namespace

std::unique_ptr<Pictures> openPictures(const std::string& path, std::string* error) {
    auto p = std::make_unique<DecoderPictures>();
    if (!p->open(path, error)) return nullptr;
    return p;
}

AudioBufferPtr sound(const std::string& path, int sampleRate, std::string* error,
                     const std::atomic<bool>* cancel, const std::vector<int>& channels) {
    return decodeAudio(path, sampleRate, error, cancel, channels);
}

bool soundStereoBlocks(const std::string& path, int sampleRate, size_t block,
                       const std::function<bool(const std::vector<float>& stereo)>& sink,
                       std::string* error, const std::atomic<bool>* cancel) {
    return decodeAudioStereoBlocks(path, sampleRate, block, sink, error, cancel);
}

}  // namespace montage::reading
