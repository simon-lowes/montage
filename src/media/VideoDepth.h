// Montage — steady depth for video: Video Depth Anything Small (Sili Chen et al., ByteDance, Apache-2.0) on ONNX
// Runtime. A still's depth (media/DepthMap.h) is worked out frame by frame and shimmers on video; this model looks at
// 32 frames at a time, so a surface keeps its depth as the camera moves. A clip's depth is analysed once and kept on
// disk; the depth effects (Lens Blur (Depth), Depth Fog, Depth Map, Relight, depth masks, Sky Replacement) use it
// where it reaches, and the still model elsewhere.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "DepthMap.h"
#include "FrameTiming.h"
#include "ModelFiles.h"

namespace montage {

// The authors' checkpoint (116 MB, video_depth_anything_vits.pth), downloaded on first use; the network's graphs
// without weights are compiled in (scripts/gen-vda-graph.py). $MONTAGE_VIDEO_DEPTH_MODEL names another folder,
// $MONTAGE_VIDEO_DEPTH_MODEL_URL a mirror.
const ModelPack& videoDepthModel();
bool videoDepthAvailable();  // built with ONNX Runtime

// Depth for `count` consecutive frames (`frameAt(i, img)` gives frame i, premultiplied RGBA, display-referred), steady
// from one to the next, run as its authors run it: windows of 32 frames, each starting with ten frames of the last
// (its first frame and every twelfth, and the last eight), its depth fitted to the last window's on the first two
// (scale and shift) and blended into it over the eight. `sink(i, depth)` is given each frame's disparity in order
// (nearer is larger, not yet stretched); `lo` and `hi` come back as the whole run's 1st and 99th percentiles, to
// stretch every frame alike. The short side runs at `size` (a multiple of 14; 518 as trained, less for frames wider
// than 16:9). `progress` (0..1) may return false to stop.
// It runs on the GPU where the GPU compositor is set up on one that has compute (render/VideoDepthGpu.h), else (or should
// the GPU fail) on ONNX Runtime.
bool estimateVideoDepth(int count, const std::function<bool(int, Image&)>& frameAt,
                        const std::function<bool(int, const DepthMap&)>& sink, float& lo, float& hi, int size = 518,
                        const std::function<bool(double)>& progress = {}, std::string* error = nullptr);
class VideoDepthStages;
// The same on `stages` (a stand-in model's, or one place's alone) in place of the model's.
bool estimateVideoDepth(VideoDepthStages& stages, int count, const std::function<bool(int, Image&)>& frameAt,
                        const std::function<bool(int, const DepthMap&)>& sink, float& lo, float& hi, int size = 518,
                        const std::function<bool(double)>& progress = {}, std::string* error = nullptr);
// The same on the GPU's stages (null: none) and, for a part they cannot run, on ONNX Runtime's, made by `onnx` when first
// needed: a part whose buffers are larger than the device lets a shader read (VideoDepthStages::tooLarge) goes there and
// the others stay on the GPU; after any other failure all that is left goes there.
bool estimateVideoDepth(std::shared_ptr<VideoDepthStages> onGpu, const std::function<std::shared_ptr<VideoDepthStages>(std::string*)>& onnx,
                        int count, const std::function<bool(int, Image&)>& frameAt, const std::function<bool(int, const DepthMap&)>& sink,
                        float& lo, float& hi, int size = 518, const std::function<bool(double)>& progress = {}, std::string* error = nullptr);

// How many frames the network's encoder and decoder take at once (8, fewer where the frames are large, or where the
// graphics device lets a shader read less of a buffer than 8 need): each batch one run of each, a dispatch a layer for
// them all. For tests, another (1: each frame on its own; 0: the default).
int videoDepthBatch();
void setVideoDepthBatchForTesting(int frames);

// ---- The network's parts ----------------------------------------------------------------------------------------
// The network in its three parts, as estimateVideoDepth runs them, for h x w patches (the picture's sides over 14):
// the encoder frame by frame, the temporal modules a window of 32 frames at a time, the decoder frame by frame.
// Pictures are flat floats, [frames, channels, height, width].
class VideoDepthStages {
public:
    virtual ~VideoDepthStages() = default;
    // `n` frames [n, 3, 14 h, 14 w] (ImageNet-normalised RGB) into the four feature maps [n, 48 | 96 | 192 | 384, h, w].
    virtual bool encode(const float* frames, int n, int h, int w, std::vector<float> (&layers)[4], std::string* error) = 0;
    // A window's third and fourth feature maps ([32, 192, h, w], [32, 384, h, w]) into its path3 [32, 64, 2 h, 2 w].
    virtual bool temporal(const float* layer3, const float* layer4, int h, int w, std::vector<float>& path3, std::string* error) = 0;
    // `n` frames' path3 [n, 64, 2 h, 2 w], layer2 and layer1 into their disparity [n, 14 h, 14 w].
    virtual bool decode(const float* path3, const float* layer2, const float* layer1, int n, int h, int w, std::vector<float>& depth,
                        std::string* error) = 0;
    // Whether the part that failed last failed for the size of its buffers alone (the GPU's: a smaller one would run).
    virtual bool tooLarge() const { return false; }
};
// The network on ONNX Runtime, from `folder` (the three graphs and the weights' data/ beside them; "" the model's own,
// unpacked when first asked for). Null, with why, without ONNX Runtime or the model.
std::shared_ptr<VideoDepthStages> videoDepthOnnx(const std::string& folder = {}, std::string* error = nullptr);
// The model's folder with its weights unpacked (unpacked now if they are not), or "" with why.
std::string videoDepthFolder(std::string* error = nullptr);
// The weights by their names in the graphs ("net.pretrained.blocks.0.attn.qkv.weight", say), each with its shape:
// read from `folder`'s data/ files, or from a graph where the graphs hold them.
struct VideoDepthTensor {
    std::vector<int64_t> dims;
    std::shared_ptr<const std::vector<float>> values;
};
bool videoDepthWeights(const std::string& folder, std::map<std::string, VideoDepthTensor>& weights, std::string* error = nullptr);
// For tests: a stand-in model in `folder`, the graphs and weights of their sizes drawn at random from `seed` (each
// tensor scaled to keep the network's values moderate). False, with why, if it could not be written.
bool makeVideoDepthStandIn(const std::string& folder, unsigned seed, std::string* error = nullptr);

// ---- A clip's depth, analysed and kept --------------------------------------------------------------------------
// Analyses media seconds `start`..`end` of the video at `path` (every frame, up to 30 a second) and keeps the result
// in the cache folder (beside the render cache), where analysedDepth finds it. A file has one analysis: analysed
// again, the new one covers what the old did too (so other clips of it keep theirs), stretched over the whole of it.
// False if cancelled (`progress` returning false) or on failure.
bool analyzeVideoDepth(const FramesOf& media, double start, double end, int size = 518,
                       const std::function<bool(double)>& progress = {}, std::string* error = nullptr);
// The same with the depth worked out by `estimate` (as estimateVideoDepth does it, given the frames' count, the frames at
// the size the model would run at and where each frame's depth goes) in place of the model: depth made some other way.
using VideoDepthEstimate = std::function<bool(int count, const std::function<bool(int, Image&)>& frameAt,
                                              const std::function<bool(int, const DepthMap&)>& sink, float& lo, float& hi)>;
bool analyzeVideoDepth(const FramesOf& media, double start, double end, const VideoDepthEstimate& estimate, int size = 518,
                       std::string* error = nullptr);
// The analyses of several files that show one scene (a stereo clip's eyes) stretched over one range, the widest of
// theirs, so that one distance is one depth in each (each analysed on its own is stretched over its own). False where
// one of them has no analysis, or it cannot be written.
bool shareAnalysedDepthRange(const std::vector<std::string>& paths, std::string* error = nullptr);

// What was analysed for the file as it is now (the same size and modification time): its media range (the first and
// last frames analysed, `step` seconds apart; the depth reaches a step beyond either end), or false.
bool analysedDepthRange(const std::string& path, double& start, double& end, double* step = nullptr);
// What tells this analysis of the file from another ("" none), for keys of what was made from it.
std::string analysedDepthStamp(const std::string& path);

// The analysed depth of the frame shown at media time `seconds` (0 far, 1 near, stretched over the whole analysis),
// between the two analysed frames either side where not every frame was analysed; null where the analysis does not reach (more than a frame beyond either end) or there
// is none. The last few are kept in memory.
std::shared_ptr<const DepthMap> analysedDepth(const std::string& path, double seconds);

// A frame's depth for the effects that use it: the analysis's at media time `seconds` of `path` where there is one,
// else the still model's on `img` (cachedDepth) when it is installed; null when neither. `path` "" (a generator, say)
// always takes the still model's. (The compositor finds a clip's own: the right eye's analysis for a stereo clip's
// right eye, a 360° view's part of the sphere's, a nested sequence's clips' composited.)
std::shared_ptr<const DepthMap> frameDepth(const Image& img, const std::string& path, double seconds);

// The folder kept analyses are in ($MONTAGE_DEPTH_CACHE, or "depth" in the app's cache folder).
std::string videoDepthCacheDirectory();

}  // namespace montage
