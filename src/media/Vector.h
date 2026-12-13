// Montage — vector media: Lottie animations (.json, and packaged as .lottie) and SVG graphics, rendered with ThorVG
// at the size they are shown, so they stay sharp at any scale. They play through VideoDecoder like any other footage,
// with transparency. A Lottie's text in fonts it does not carry is drawn in the installed font (media/LottieDocument.h).
#pragma once

#include <memory>
#include <string>

#include "Image.h"

namespace montage {

struct VectorInfo {
    int width = 0, height = 0;
    double fps = 0;        // 0 for a still
    double duration = 0;   // seconds; 0 for a still
    bool animated = false;
    std::string codec;     // "svg", "pdf" or "lottie"
};

class VectorDocument;

// True for a .svg file, a .pdf (its first page, media/Pdf.h), one layer of either (media/VectorLayers.h), a .lottie
// package, or a .json file holding a Lottie animation (when ThorVG is built in).
bool isVectorPath(const std::string& path);
bool vectorSupport();

// `layer`: what of the file a clip shows (Clip::layer): for a Lottie, the clip's words for its text layers.
std::shared_ptr<VectorDocument> openVector(const std::string& path, VectorInfo& info, std::string* error = nullptr,
                                           const std::string& layer = {});
// The picture at media time `t` (clamped to the animation), w x h, straight
// alpha. Safe to call from several threads (each document renders one at a time).
Frame16Ptr renderVector(VectorDocument& doc, double t, int w, int h);

}  // namespace montage
