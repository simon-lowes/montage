// Montage — an open physically based surface (media/OpenPbr.h) made from a 3D model's or a 3D title's settings: the
// "pbr" settings (Surface: Open Physically Based), each input's value and the picture its texture is taken from, a
// video track's ("track:<id>") or a clip or still in the bin ("media:<id>"), as the compositor finds them at the frame.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/Model.h"
#include "media/Image.h"
#include "media/OpenPbr.h"

namespace montage {

// What an input is connected to, as a picture at the frame being drawn, in the sequence's working space
// (premultiplied): a track's as it shows on the canvas, a bin item's its own frame; empty when it shows nothing. The compositor sets one around each 3D title
// and model it draws (render/Compositor.cpp).
using SurfacePictures = std::function<Image(const std::string& connection)>;
class SurfacePictureScope {
public:
    explicit SurfacePictureScope(SurfacePictures pictures);
    ~SurfacePictureScope();
    SurfacePictureScope(const SurfacePictureScope&) = delete;
    SurfacePictureScope& operator=(const SurfacePictureScope&) = delete;

private:
    SurfacePictures pictures_;
    const SurfacePictures* previous_;
};
const SurfacePictures* currentSurfacePictures();

// The inputs a surface's settings name (each "pbr_<name>", its picture "pbr_<name>_map"), in OpenPbrMaterial's order;
// IORs take no picture.
struct SurfaceSetting {
    OpenPbrMaterial::Input input;
    const char* name;
    bool mapped;
};
const std::vector<SurfaceSetting>& surfaceSettings();

// Whether effect `g` (a "model3d" or "title3d" generator) is drawn with an open surface at its frame lt.
bool usesSurface(const Effect& g, FrameTime lt);
// The surface its settings make at lt (null when it uses none): colours as the Inspector shows them made linear, the
// numbers as they are (percentages as shares), and each input's picture through the current SurfacePictureScope as a
// texture: a colour input's in linear light (Rec. 709 primaries), a number's as the picture shows its values.
std::shared_ptr<const OpenPbrMaterial> settingsSurface(const Effect& g, FrameTime lt, const Sequence& seq);

// A picture (premultiplied, in the sequence's working space) as a texture of numbers: its values as the display shows
// them (BT.1886, Rec. 709), straight, at most `largest` pixels across.
std::shared_ptr<const ModelTexture> pictureNumbers(const Image& layer, const Sequence& seq, int largest = 2048);

// A 3D title drawn alone with an open surface (usesSurface) at its frame lt, w x h output pixels, `scale` output pixels
// a sequence pixel: through its own camera, lit by its own light (a sun from its light's direction and its ambient
// share), premultiplied in Rec. 709 as the other generators draw. Its faces' track pictures are not drawn: the
// surface's inputs take pictures in their place.
Image renderSurfaceTitle(const Effect& g, FrameTime lt, int w, int h, double scale, FrameTime duration, const Sequence& seq);

}  // namespace montage
