// Montage — open physically based surfaces for 3D models and 3D titles, after the OpenPBR Surface model (the
// Academy Software Foundation's open specification): a base (its weight, colour and metalness), a dielectric specular
// layer over it (weight, colour, roughness, index of refraction), transmission in place of the base's diffuse
// (weight, colour), a coat over everything (weight, colour, roughness, index of refraction), emission under the coat
// (luminance in nits, colour) and the surface's opacity. Every input is a value times a texture's when it has one:
// a file's texture (a glTF material's) or a picture (a clip's frame, a still) put there by a model's or a title's
// settings. render/ModelRender.h draws it.
#pragma once

#include <array>
#include <memory>

namespace montage {

struct ModelTexture;  // (media/Model3D.h)

// One input: its value (a colour, or a number in [0]) times what its texture holds at the surface, when it has one: a
// colour input takes the texture's colour (linear light), a number one channel of it (`channel` 0 to 3: red, green,
// blue, alpha; -1: its luminance). A number from a texture that holds colours (sRGB) is read as the colour is shown
// (its values as they are written, not made linear), as a grey picture painted as a roughness or weight map means.
struct OpenPbrInput {
    std::array<float, 3> value{0, 0, 0};
    int texture = -1;                             // the model's texture (Model::textures), -1: none
    std::shared_ptr<const ModelTexture> picture;  // or a picture in its place (it wins)
    int channel = -1;
    bool textured() const { return texture >= 0 || picture != nullptr; }
};

struct OpenPbrMaterial {
    enum Input {
        BaseWeight,
        BaseColor,
        BaseMetalness,
        SpecularWeight,
        SpecularColor,
        SpecularRoughness,
        SpecularIor,
        TransmissionWeight,
        TransmissionColor,
        CoatWeight,
        CoatColor,
        CoatRoughness,
        CoatIor,
        EmissionLuminance,  // nits: 100 shows as white (1.0 linear)
        EmissionColor,
        GeometryOpacity,
        GeometryNormal,  // a tangent-space normal map (its value's [0]: how strongly it bends the normal)
        kInputs
    };
    std::array<OpenPbrInput, kInputs> inputs;
    // The defaults OpenPBR gives: a grey dielectric (base 0.8, roughness 0.3, IOR 1.5), no coat, emission or
    // transmission, opaque.
    OpenPbrMaterial() {
        auto set = [&](Input i, float a, float b, float c) { inputs[i].value = {a, b, c}; };
        set(BaseWeight, 1, 0, 0), set(BaseColor, 0.8f, 0.8f, 0.8f), set(SpecularWeight, 1, 0, 0), set(SpecularColor, 1, 1, 1);
        set(SpecularRoughness, 0.3f, 0, 0), set(SpecularIor, 1.5f, 0, 0), set(TransmissionColor, 1, 1, 1), set(CoatColor, 1, 1, 1);
        set(CoatIor, 1.6f, 0, 0), set(EmissionColor, 1, 1, 1), set(GeometryOpacity, 1, 0, 0), set(GeometryNormal, 1, 0, 0);
    }
    static bool isColor(Input i) { return i == BaseColor || i == SpecularColor || i == TransmissionColor || i == CoatColor || i == EmissionColor; }
};

}  // namespace montage
