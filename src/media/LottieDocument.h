// Montage — Lottie files made ready for ThorVG (media/Vector.h): the packaged form (.lottie, dotLottie: a zip of a
// manifest, its animations, images and fonts) opened to its animation with its images and fonts inside it; a clip's own
// words for its text layers; and text in fonts the file does not carry drawn from the installed font's outlines (as
// glyphs in the file, the form Lottie keeps its own glyphs in), so a title animation designed with a font installed
// here plays in that font and takes new words.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace montage {

bool isDotLottiePath(const std::string& path);  // a .lottie file
// The animation a .lottie holds (the manifest's first, or the one it starts on), as Lottie JSON with the package's
// images and fonts inside it. False with why when it is not a package or holds no animation.
bool unpackDotLottie(const std::string& bytes, std::string& json, std::string* error = nullptr);

// A Lottie's text layers (in its compositions too), by name, each with its words (as they are at its first key) and
// its font's family and style.
struct LottieTextLayer {
    std::string name, text, family, style, font;
};
std::vector<LottieTextLayer> lottieTextLayers(const std::string& json);

// The words to put in text layers, by layer name (every key of each layer of that name takes them, keeping its
// style).
using LottieTexts = std::map<std::string, std::string>;
// A clip's words for its Lottie's text as the clip's layer string (Clip::layer: "text:" and JSON {"<layer>": "<words>"}),
// and back; "" when there are none. False when `layer` is not one.
std::string lottieTextsLayer(const LottieTexts& texts);
bool parseLottieTextsLayer(const std::string& layer, LottieTexts& texts);
// A Lottie file's JSON: a .json as it is, a .lottie unpacked. False with why when it cannot be read.
bool readLottieJson(const std::string& file, std::string& json, std::string* error = nullptr);

// Prepares a Lottie's JSON for drawing: `texts` put in, and every font it uses but does not carry (no glyphs for the
// words, nothing embedded) given the glyphs of the installed font of its family and style (Qt's nearest when there is
// none), at the size Lottie keeps glyphs at (100). `notes` says what could not be done. The JSON is left as it was
// when there is nothing to do.
std::string prepareLottie(const std::string& json, const LottieTexts& texts = {}, std::vector<std::string>* notes = nullptr);

}  // namespace montage
