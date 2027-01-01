// Native-only engine pieces that are unavailable in the browser preview build.
// No mangled C names: VideoDecoder's constructor and destructor are defined normally by including its member headers.
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QFile>
#include "media/Av2.h"
#include "media/CameraSolve.h"
#include "media/Decoder.h"
#include "media/FrameTiming.h"
#include "media/Image.h"
#include "media/ImageSequence.h"
#include "media/JpegXs.h"
#include "media/Jxl.h"
#include "media/MediaReader.h"
#include "media/Mlv.h"
#include "media/MotionData.h"
#include "media/Pulldown.h"
#include "media/Vector.h"
#include "media/VisualSearch.h"
#include "render/DcpMxf.h"
#include "render/Ofx.h"

namespace montage {

namespace {
void unavailable(std::string* e, const char* what) {
    if (e) *e = std::string(what) + " is not available in the web preview";
}
}  // namespace

// Reader destructors required by VideoDecoder's unique_ptr members.
struct Av2Reader::State {};
struct JxsReader::State {};
struct JxlAnimationReader::State {};
Av2Reader::~Av2Reader() = default;
JxsReader::~JxsReader() = default;
JxlAnimationReader::~JxlAnimationReader() = default;
MlvReader::~MlvReader() = default;

PacketUse::PacketUse(const AVCodecParameters*) {}

// Decoding: the browser decodes media instead.
VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() = default;
bool VideoDecoder::open(const std::string&, std::string* e) {
    unavailable(e, "Decoding");
    return false;
}
void VideoDecoder::close() {}
Frame16Ptr VideoDecoder::frameAt(double, int, int, bool, bool) { return nullptr; }
AudioBufferPtr decodeAudio(const std::string&, int, std::string* e, const std::atomic<bool>*, const std::vector<int>&, bool) {
    unavailable(e, "Decoding");
    return nullptr;
}
bool decodeAudioStereoBlocks(const std::string&, int, size_t, const std::function<bool(const std::vector<float>&)>&,
                             std::string* e, const std::atomic<bool>*, const std::vector<int>&, double) {
    unavailable(e, "Decoding");
    return false;
}
FramesOf::FramesOf(const MediaItem& m, std::string file) : path(std::move(file)) { (void)m; }
const YcbcrPlanes* planesInMemory(const YcbcrPlanes& p) { return &p; }

// Temporary Task 4 seam stubs (replaced by WebMediaReader.cpp in Task 5, Ruling R7).
namespace reading {
std::unique_ptr<Pictures> openPictures(const std::string&, std::string* e) {
    unavailable(e, "Pictures");
    return nullptr;
}
AudioBufferPtr sound(const std::string&, int, std::string* e, const std::atomic<bool>*, const std::vector<int>&) {
    unavailable(e, "Sound");
    return nullptr;
}
bool soundStereoBlocks(const std::string&, int, size_t, const std::function<bool(const std::vector<float>&)>&,
                       std::string* e, const std::atomic<bool>*) {
    unavailable(e, "Sound");
    return false;
}
}  // namespace reading

// Camera gyro data: not read in the browser.
bool readMotionData(const std::string&, MotionData&, std::string* e) {
    unavailable(e, "Gyro data");
    return false;
}
bool hasMotionData(const std::string&) { return false; }
bool syncMotionData(const MotionData&, const CameraMotion&, GyroSync&, std::string* e, double, const std::atomic<bool>*) {
    unavailable(e, "Gyro data");
    return false;
}
bool refineGyroLens(const FramesOf&, const MotionData&, GyroSync&, double, double, double, std::string* e,
                    const std::atomic<bool>*) {
    unavailable(e, "Gyro data");
    return false;
}
GyroPath gyroPath(const MotionData&, const GyroSync&, double, double, double, int) { return {}; }
std::string gyroPathToString(const GyroPath&) { return {}; }

// 3D camera solving: not in the browser preview.
bool solveMediaCamera(const FramesOf&, double, double, const CameraSolveOptions&, CameraSolve&, const SolveProgress&,
                      const std::atomic<bool>*, std::string* e) {
    unavailable(e, "Camera solving");
    return false;
}
bool cameraSolveFromString(const std::string&, CameraSolve&) { return false; }

// Visual search model: not in the web preview.
bool visualSearchAvailable() { return false; }
std::shared_ptr<ClipModel> ClipModel::load(std::string* e) {
    unavailable(e, "Visual search");
    return nullptr;
}
std::vector<float> ClipModel::text(const std::string&, std::string* e) const {
    unavailable(e, "Visual search");
    return {};
}

// OpenFX plugins: not in the web preview.
namespace ofx {
Registry::Registry() = default;
Registry& Registry::instance() {
    static Registry r;
    return r;
}
bool Registry::find(const std::string&, PluginDesc&) const { return false; }
bool PluginDesc::transition() const { return false; }
bool PluginDesc::generator() const { return false; }
bool isOfxType(const std::string&) { return false; }
Effect makeEffect(Project&, const PluginDesc&) { return {}; }
}  // namespace ofx

}  // namespace montage
