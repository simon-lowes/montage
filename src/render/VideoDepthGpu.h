// Montage — the video depth network (media/VideoDepth.h) on the GPU: its layers as the GPU compositor's network steps
// (render/GpuCompositor.h runNet, render/shaders/gpunet.comp), on the device in scope, with the same weights and the
// same arithmetic as the ONNX Runtime graphs (scripts/gen-vda-graph.py): the same depth, to float rounding.
#pragma once

#include <map>
#include <memory>
#include <string>

#include "media/VideoDepth.h"

namespace montage {

// The network's stages on the GPU, with the weights in `folder` (as videoDepthWeights reads them); null, with why,
// where the GPU compositor is not set up or has no compute, or the weights cannot be read. The last folder's are kept
// for the session (its weights in memory, and on each device that ran them).
std::shared_ptr<VideoDepthStages> videoDepthGpu(const std::string& folder, std::string* error = nullptr);
// The stages with weights already read (not kept: tests, a model with one changed or missing). A weight the network
// needs that is not there fails the stage that needs it, with its name.
std::shared_ptr<VideoDepthStages> videoDepthGpu(std::map<std::string, VideoDepthTensor> weights, std::string* error = nullptr);
// The convolutions and linear layers run in tiles (gpunet.comp's tiled steps: what a tile of outputs shares read once);
// for tests, the plain steps instead (false), to compare.
void setTiledVideoDepthForTesting(bool tiled);

}  // namespace montage
