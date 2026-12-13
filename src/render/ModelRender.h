// Montage — drawing 3D models (media/Model3D.h) into the picture: a z-buffered rasteriser with 2 x 2 samples a pixel
// (each triangle shaded once a pixel at the centre of the samples it covers, perspective-correct), the glTF 2.0
// metallic-roughness shading (GGX microfacets with the height-correlated Smith visibility, Schlick's Fresnel and a
// Lambert diffuse, as the glTF specification's appendix B gives it), base colour, metallic-roughness, normal and
// emissive textures sampled with mip levels and up to 8 taps along the longer axis of the pixel's footprint (so
// textures stay sharp at grazing angles), directional, point and spot lights (shadow maps for directional and spot
// lights, filtered over 3 x 3 texels), and light from a picture of the scene (a latitude-longitude HDR image: its
// diffuse light from spherical harmonics, its reflections from copies blurred for each roughness, with an analytic
// split-sum term). A ground plane can catch the model's shadows alone, as a picture to lay over the footage. A picture
// can be projected onto the surfaces through a camera (camera projection, as matte paintings are put on geometry).
// Only the nearest surface is kept at each sample, so a blended (see-through) material shows what is behind the model,
// not the model's own faces behind it; point lights cast no shadows, and masked materials cast them whole (a picture
// laid over the surfaces casts them where its alpha is at least a half).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "media/Image.h"
#include "media/Model3D.h"

namespace montage {

// A pinhole camera: a world point X is at R (X - C) in the camera's space (x right, y down, z forward), and with
// x' = x / z, y' = y / z at (screen[0] x' + screen[1] y' + screen[2], screen[3] x' + screen[4] y' + screen[5]) in the
// picture (pixels).
struct ModelCamera {
    std::array<double, 9> R{1, 0, 0, 0, 1, 0, 0, 0, 1};  // row-major, world to camera
    std::array<double, 3> C{0, 0, 0};
    std::array<double, 6> screen{1, 0, 0, 0, 1, 0};
    double nearZ = 1e-3;  // nothing nearer than this is drawn
    // Where X is in the picture; false when it is not in front of the camera. `z`: its depth in front.
    bool project(const std::array<double, 3>& X, double& px, double& py, double* z = nullptr) const;
    // The ray's direction (world, not unit length) through picture point (px, py).
    std::array<double, 3> ray(double px, double py) const;
};

struct ModelLight {
    enum class Kind { Directional, Point, Spot } kind = Kind::Directional;
    std::array<double, 3> direction{0, -1, 0};  // the way the light travels (directional, spot)
    std::array<double, 3> position{0, 0, 0};    // point, spot
    std::array<float, 3> color{1, 1, 1};
    double intensity = 3.14159265358979;  // directional: illuminance (pi lights a white diffuse face to 1); point
                                          // and spot: the same at 1 unit away
    double innerCone = 0, outerCone = 0.7854;  // spot: radians from its axis
    bool shadows = true;                        // (directional and spot)
};

// A latitude-longitude picture of the light all round (linear RGB, top row up): the middle of the picture lies along
// -z, its left and right edges along +z.
struct ModelEnvironment {
    int width = 0, height = 0;
    std::vector<float> rgb;
    // Prepared once (its harmonics and blurred copies), when first drawn with.
    struct Prepared;
    mutable std::shared_ptr<const Prepared> prepared;
};

// A picture projected through a camera onto the surfaces (as a slide projector would): each point of a surface is
// taken into the projector's picture and painted with it there, unless another surface is nearer the projector at that
// place (a depth test from the projector) or it faces away from it. Over the material's base colour, lit with it, or
// over the lit surface as it is.
struct ModelProjection {
    std::shared_ptr<const ModelTexture> picture;  // linear, premultiplied
    ModelCamera camera;                           // its pixels: the picture's, `width` x `height`
    double width = 0, height = 0;
    int material = -1;  // the surfaces of one material, or all (-1)
    float mix = 1;      // how much of the picture is laid over (where its alpha is whole)
    bool lit = false;   // as base colour, lit as the surface is (else shown as it is)
};

// Everything that casts shadows in one scene (models, other 3D layers' cards), so that one shadow map a light is made
// for them all and each surface drawn in that scene, and each ground, samples it: each takes the others' shadows and
// casts its own onto them, made once a light however many there are. A caster's triangles are in the world and cast
// where its picture's alpha (`coverage`, the triangles' uvs into it, over those of `coverageMaterial`, -1 all; null:
// everywhere) is at least a half; the maps cover them all (`reach` widens the bounds).
struct ModelShadowMap;
// How a shadow map sees, for a caster that draws itself into it (ModelShadowWorld::Caster::draw): a point's depth is
// along `forward` from `origin`, and its texel (size x size) at u = (x / extent / 2 + 0.5) size, v = (0.5 - y / extent
// / 2) size, for x and y its offsets along `right` and `up` (divided by its depth when `perspective`).
struct ModelShadowView {
    bool perspective = false;
    std::array<double, 3> origin{0, 0, 0}, right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, 1};
    double extent = 1;
    int size = 0;
};
struct ModelShadowWorld {
    struct Caster {
        PosedTriangles triangles;
        std::shared_ptr<const ModelTexture> coverage;
        int coverageMaterial = -1;
        int ground = -1;  // the ground its shadow falls on (an index the scene gives its grounds; -1: none)
        // Or what draws itself into a map (Gaussian splats): each texel's depth where it is first covered, +inf where
        // not, into `depth` (size x size, the nearest kept). Its bounds are given with reach(lo, hi).
        std::function<void(const ModelShadowView& view, std::vector<float>& depth)> draw;
    };
    std::vector<Caster> casters;
    std::array<double, 3> lo{0, 0, 0}, hi{0, 0, 0};
    bool bounded = false;
    // Widens the bounds the maps cover to the triangles'.
    void reach(const PosedTriangles& t);
    void reach(const std::array<double, 3>& lo, const std::array<double, 3>& hi);
    // The map for `light` (made the first time it is asked for, the same light asking again given the same one; null
    // for a point light or with nothing casting). Besides the nearest of all, it keeps, from the same pass, the nearest
    // of each ground's casters, so a ground is shadowed by its own casters even where another is nearer the light.
    std::shared_ptr<const ModelShadowMap> map(const ModelLight& light, int size, bool serial = false) const;

private:
    mutable std::mutex mutex_;
    struct Made;
    mutable std::vector<std::shared_ptr<Made>> made_;
};
// How many shadow maps have been made since the program started (each a pass over the casters for one light).
uint64_t modelShadowPasses();
// For what is lit outside renderModel (splats): how much of the light reaches world point P through map `m` (0..1, over
// 3 x 3 texels, biased as a surface at cosine NdotL to the light is), and the way towards `light` from P and the light
// it brings there (rgb; false when none reaches).
double shadowMapLight(const ModelShadowMap& m, const std::array<double, 3>& P, double NdotL);
bool lightReaching(const ModelLight& light, const std::array<double, 3>& P, std::array<double, 3>& L, double E[3]);

struct ModelScene {
    PosedTriangles triangles;  // in the world
    const Model* model = nullptr;  // their materials and textures (null: the default material)
    std::vector<ModelLight> lights;
    std::array<float, 3> ambient{0, 0, 0};  // light from all round, where there is no environment
    std::shared_ptr<const ModelEnvironment> environment;
    double environmentRotation = 0;  // radians about +y
    float environmentIntensity = 1;
    // A ground plane (y = groundHeight) that shows only the shadows falling on it, as black at the share of light
    // they take away (times groundStrength).
    bool ground = false;
    double groundHeight = 0;
    float groundStrength = 1;
    float opacity = 1;
    // A picture covering the surfaces of one material (or all, -1) in place of their base colour (with its alpha); lit
    // as they are, or shown as it is (`pictureAsIs`).
    std::shared_ptr<const ModelTexture> picture;
    int pictureMaterial = -1;
    bool pictureAsIs = false;
    // An open physically based surface (media/OpenPbr.h) in place of the materials of one material (or all, -1): a
    // model's or a 3D title's settings, its inputs' pictures in it. Where `picture` covers the same surfaces, it is
    // their base colour, as it is a material's.
    std::shared_ptr<const OpenPbrMaterial> surface;
    int surfaceMaterial = -1;
    std::shared_ptr<const ModelProjection> projection;
    bool castsShadows = true;  // these triangles cast shadows (off: they only take the shared scene's)
    // A shared scene of casters (in place of these triangles' own: they are among its casters when they cast): every light but a point light takes its map from it, and the ground takes the shadows of only the casters
    // in `groundCasters` (indices into it), those whose shadows fall on this ground.
    std::shared_ptr<const ModelShadowWorld> shadowWorld;
    std::vector<int> groundCasters;
    // Lit as a 3D title lights itself (render/Title3D.h), in place of the materials' shading and the lights': 6 a
    // vertex of the triangles (the factor and highlight, then keep and the colour added; display-referred), each pixel
    // min(1, base x factor + highlight) with base its material's base colour texture's colour (straight) x keep +
    // added, made linear as BT.1886 has it. Light `ownLightShadows` (an index into lights, -1: none) adds nothing
    // itself, but where its shadows fall they take away the factor's share above `ownAmbient` and the highlight.
    std::vector<float> ownLight;
    float ownAmbient = 0;
    int ownLightShadows = -1;
};

struct ModelRenderOptions {
    bool serial = false;  // on this thread alone (the result is the same)
    int shadowSize = 2048;
};

// The scene through the camera, w x h, linear light, premultiplied. `depth` (w x h): the nearest drawn surface's
// depth in front of the camera (the ground's where only its shadow is), 0 where nothing is drawn.
Image renderModel(const ModelScene& scene, const ModelCamera& camera, int w, int h, std::vector<float>* depth = nullptr,
                  const ModelRenderOptions& options = {});

}  // namespace montage
