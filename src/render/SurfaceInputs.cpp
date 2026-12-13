#include "SurfaceInputs.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "media/Model3D.h"
#include "render/ColorSpace.h"
#include "render/ModelClip.h"
#include "render/Processing.h"
#include "render/Title3D.h"

namespace montage {

namespace {
thread_local const SurfacePictures* tPictures = nullptr;
}

SurfacePictureScope::SurfacePictureScope(SurfacePictures pictures) : pictures_(std::move(pictures)), previous_(tPictures) {
    tPictures = pictures_ ? &pictures_ : nullptr;
}
SurfacePictureScope::~SurfacePictureScope() { tPictures = previous_; }
const SurfacePictures* currentSurfacePictures() { return tPictures; }

const std::vector<SurfaceSetting>& surfaceSettings() {
    using I = OpenPbrMaterial;
    static const std::vector<SurfaceSetting> all{
        {I::BaseWeight, "base_weight", true},
        {I::BaseColor, "base_color", true},
        {I::BaseMetalness, "base_metalness", true},
        {I::SpecularWeight, "specular_weight", true},
        {I::SpecularColor, "specular_color", true},
        {I::SpecularRoughness, "specular_roughness", true},
        {I::SpecularIor, "specular_ior", false},
        {I::TransmissionWeight, "transmission_weight", true},
        {I::TransmissionColor, "transmission_color", true},
        {I::CoatWeight, "coat_weight", true},
        {I::CoatColor, "coat_color", true},
        {I::CoatRoughness, "coat_roughness", true},
        {I::CoatIor, "coat_ior", false},
        {I::EmissionLuminance, "emission_luminance", true},
        {I::EmissionColor, "emission_color", true},
        {I::GeometryOpacity, "opacity", true},
        {I::GeometryNormal, "normal", true},
    };
    return all;
}

bool usesSurface(const Effect& g, FrameTime lt) { return (g.type == "model3d" || g.type == "title3d") && std::lround(g.p("pbr", lt, 0)) == 1; }

std::shared_ptr<const OpenPbrMaterial> settingsSurface(const Effect& g, FrameTime lt, const Sequence& seq) {
    if (!usesSurface(g, lt)) return nullptr;
    auto out = std::make_shared<OpenPbrMaterial>();
    const OpenPbrMaterial defaults;
    // (a colour as the Inspector shows it, made linear as a shape's is)
    auto lin = [](double v) { return float(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4)); };
    // (each picture once a frame, as colours or as numbers)
    std::map<std::pair<std::string, bool>, std::shared_ptr<const ModelTexture>> made;
    const SurfacePictures* pictures = currentSurfacePictures();
    for (const SurfaceSetting& s : surfaceSettings()) {
        OpenPbrInput& in = out->inputs[s.input];
        const std::string name = std::string("pbr_") + s.name;
        const bool colour = OpenPbrMaterial::isColor(s.input);
        const std::array<float, 3>& def = defaults.inputs[s.input].value;
        if (colour) {
            in.value = {lin(g.p(name + ".r", lt, def[0])), lin(g.p(name + ".g", lt, def[1])), lin(g.p(name + ".b", lt, def[2]))};
        } else {
            // (weights, roughnesses and opacity are shares, set as percentages; indices, the emission's nits and the
            // normal map's strength as they are)
            const bool share = s.input != OpenPbrMaterial::SpecularIor && s.input != OpenPbrMaterial::CoatIor &&
                               s.input != OpenPbrMaterial::EmissionLuminance && s.input != OpenPbrMaterial::GeometryNormal;
            const std::string key = s.input == OpenPbrMaterial::GeometryNormal ? "pbr_normal_scale" : name;
            in.value[0] = float(share ? g.p(key, lt, def[0] * 100) / 100 : g.p(key, lt, def[0]));
        }
        if (!s.mapped || !pictures) continue;
        const std::string connection = g.s(name + "_map");
        if (connection.empty()) continue;
        // (a normal map's values are numbers too, not colours)
        auto& tex = made[{connection, colour}];
        if (!tex) {
            const Image pic = (*pictures)(connection);
            if (pic.empty()) continue;
            tex = colour ? pictureTexture(pic, seq) : pictureNumbers(pic, seq);
        }
        in.picture = tex;
        in.channel = -1;
    }
    return out;
}

std::shared_ptr<const ModelTexture> pictureNumbers(const Image& layer, const Sequence& seq, int largest) {
    if (layer.empty()) return nullptr;
    largest = std::max(1, largest);
    const SceneGrading* sg = currentSceneGrading();
    const ColorSpace& from = sg ? *sg->linear : sequenceColorSpace(seq);
    double mtx[9];
    primariesMatrix(from.primaries, Primaries::Bt709, mtx);
    const int step = std::max(1, (std::max(layer.width, layer.height) + largest - 1) / largest);
    const int w = (layer.width + step - 1) / step, h = (layer.height + step - 1) / step;
    std::vector<float> rgba(size_t(w) * size_t(h) * 4);
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                double sum[4] = {0, 0, 0, 0};
                int n = 0;
                for (int sy = y * step; sy < std::min(layer.height, (y + 1) * step); ++sy)
                    for (int sx = x * step; sx < std::min(layer.width, (x + 1) * step); ++sx, ++n) {
                        const float* q = layer.at(sx, sy);
                        const float a = std::clamp(q[3], 0.0f, 1.0f);
                        if (!(a > 1e-6f)) continue;
                        double l[3];
                        for (int k = 0; k < 3; ++k) l[k] = toLinear(from.transfer, q[k] / a);
                        // (each value as the display shows it, under the picture's coverage: premultiplied, as the
                        // renderer takes pictures)
                        for (int k = 0; k < 3; ++k)
                            sum[k] += fromLinear(Transfer::Bt1886, std::max(0.0, mtx[k * 3] * l[0] + mtx[k * 3 + 1] * l[1] + mtx[k * 3 + 2] * l[2])) * a;
                        sum[3] += a;
                    }
                float* o = rgba.data() + (size_t(y) * size_t(w) + size_t(x)) * 4;
                for (int k = 0; k < 4; ++k) o[k] = float(sum[k] / std::max(1, n));
            }
    });
    auto t = std::make_shared<ModelTexture>(linearModelTexture(w, h, std::move(rgba)));
    t->wrapS = t->wrapT = ModelTexture::Wrap::Clamp;
    return t;
}

Image renderSurfaceTitle(const Effect& g, FrameTime lt, int w, int h, double scale, FrameTime duration, const Sequence& seq) {
    Title3DMesh mesh;
    if (w <= 0 || h <= 0 || !title3dMesh(g, double(lt), seq.width, seq.height, duration, seq.fpsValue(), mesh))
        return Image(std::max(1, w), std::max(1, h));
    ModelCamera cam = mesh.camera;
    for (double& v : cam.screen) v *= scale;
    ModelScene scene;
    scene.triangles = std::move(mesh.triangles);
    scene.model = mesh.model.get();
    scene.opacity = float(mesh.opacity);
    scene.surface = settingsSurface(g, lt, seq);
    // (its own light: a sun from where the title's light is, lighting a white face to 1, and its share of ambient)
    ModelLight sun;
    sun.direction = {-mesh.toLight[0], -mesh.toLight[1], -mesh.toLight[2]};
    sun.shadows = false;
    scene.lights.push_back(sun);
    scene.ambient = {mesh.ambient, mesh.ambient, mesh.ambient};
    Image img = renderModel(scene, cam, w, h);
    // Linear light into Rec.709 (as the other generators draw), straight then premultiplied again.
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < img.width; ++x) {
                float* q = img.at(x, y);
                if (q[3] <= 0) continue;
                for (int k = 0; k < 3; ++k) q[k] = float(fromLinear(Transfer::Bt1886, std::max(0.0, double(q[k] / q[3])))) * q[3];
            }
    });
    return img;
}

}  // namespace montage
