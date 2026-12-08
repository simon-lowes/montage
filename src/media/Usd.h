// Montage — USD scenes (OpenUSD's file formats), read without the reference library: USDA text, USDC binary ("crate",
// versions 0.4 to 0.11, with its LZ4 and integer compression) and USDZ packages (a zip whose first file is the root
// layer, with the textures and layers it uses beside it). Each layer becomes a tree of prims with their attributes
// (defaults and time samples), relationships and connections. A stage composes the root layer with its sublayers,
// references and payloads (to prims in the same layer, or in files beside it or in the same package, with their time
// offsets), the variants selected, inherits, specializes and relocates, into one flattened tree, in USD's order of
// strength (see openStage); value clips and variant fallbacks are not composed. Asset paths are resolved where they
// were authored, so a texture named in a referenced file is found beside that file. A layer can be written back as
// USDA with its arcs kept (writeLayer), and a stage's layers collected and written again without flattening them
// (collectStageLayers, writeStageLayers).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace montage {
class ZipReader;
}

namespace montage::usd {

// An attribute's or metadatum's value: numbers (every component of every element in order; a bool is 0 or 1;
// quaternions as x, y, z, w; matrices row by row, as USD writes them) or texts (strings, tokens, asset paths and
// paths), as one value or an array.
struct Value {
    enum class Kind { None, Number, Text, Block } kind = Kind::None;  // Block: explicitly no value ("None")
    std::vector<double> numbers;
    std::vector<std::string> texts;
    int width = 1;  // components an element (3 for a vector of three, 16 for a 4 x 4 matrix)
    bool array = false;
    bool asset = false;  // texts are asset paths (resolved by the stage: see Stage::readAsset)
    size_t size() const;  // elements
    double number(size_t i = 0, double fallback = 0) const;
    std::string text(size_t i = 0) const;
    bool empty() const { return kind == Kind::None || kind == Kind::Block; }
};

struct Attribute {
    std::string typeName;  // as USD names it: "point3f[]", "token", "matrix4d"...
    bool uniform = false;
    Value value;  // its default
    std::vector<std::pair<double, Value>> samples;  // by time code, in order
    std::vector<std::string> connections;            // the attribute paths it reads from ("/Mat/Tex.outputs:rgb")
    std::map<std::string, Value> meta;               // interpolation, elementSize, colorSpace...
    // Its value at time code t: the default with no samples; held before the first sample and after the last; linear
    // between samples of the same size (slerped for quaternions), else the earlier one.
    Value at(double t) const;
    bool animated() const { return samples.size() > 1; }
    std::string metaText(const std::string& key, const std::string& fallback = {}) const;
};

// A reference or payload: a prim in another layer (`asset` empty: this one) or that layer's default prim (`prim`
// empty), its times shifted by t * scale + offset.
struct Arc {
    std::string asset, prim;
    double offset = 0, scale = 1;
};

struct Prim {
    std::string name, typeName;
    enum class Specifier { Def, Over, Class } specifier = Specifier::Def;
    std::vector<Prim> children;
    std::map<std::string, Attribute> attributes;
    std::map<std::string, std::vector<std::string>> relationships;  // their target paths
    std::vector<Arc> references, payloads;
    // Class prims whose opinions it takes (paths): inherits stronger than its variants and references, specializes
    // weaker than everything else. Kept on the composed prim (mapped to where it now is) as the classes it took.
    std::vector<std::string> inherits, specializes;
    // Prim relocates as authored on it (source, target; relative to this prim unless they start with '/').
    std::vector<std::pair<std::string, std::string>> relocates;
    std::map<std::string, std::string> variantSelection;
    std::map<std::string, std::map<std::string, Prim>> variantSets;  // set, variant: what it adds to this prim
    std::vector<std::string> apiSchemas;
    std::string kind;
    bool active = true;
    // (Composing only: what its specializes arcs give from the layers they were authored in, strongest first,
    // applied once the whole stage is composed. Empty in a parsed layer and in a stage.)
    std::vector<Prim> specialized;

    Prim* child(const std::string& name);
    const Prim* child(const std::string& name) const;
    Prim& childOrNew(const std::string& name);
    const Attribute* attribute(const std::string& name) const;
    const std::vector<std::string>* relationship(const std::string& name) const;
};

struct Layer {
    Prim root;  // the pseudo-root: its children are the top prims
    std::string upAxis = "Y", defaultPrim;
    double metersPerUnit = 0.01;
    double timeCodesPerSecond = 0, framesPerSecond = 0;  // 0: not authored (24 is USD's fallback)
    double startTimeCode = 0, endTimeCode = 0;
    bool hasTimeRange = false;
    std::vector<std::string> subLayers;
    std::vector<std::pair<double, double>> subLayerOffsets;  // offset, scale
    std::vector<std::pair<std::string, std::string>> relocates;  // the layer's relocates: source, target (absolute)
    double timeCodesPerSecondOr24() const;
};

// USDA text, USDC bytes, or either by its first bytes. False with `error` when it cannot be read.
bool parseUsda(const std::string& text, Layer& out, std::string* error = nullptr);
bool parseUsdc(const std::string& bytes, Layer& out, std::string* error = nullptr);
bool parseLayer(const std::string& bytes, Layer& out, std::string* error = nullptr);

// Reads a file whole (empty when it cannot), so the caller sees and limits what is read.
using FileReader = std::string (*)(const std::string& path);

// A composed stage: its layer has every arc flattened, and its asset paths resolved (to a file path, or to
// "package.usdz[inner/path]" for one in a package).
struct Stage {
    Layer layer;
    std::string path;                // the root layer's file
    std::vector<std::string> files;  // every file read (the root layer, its packages and the layers it composed)
    std::vector<std::string> notes;  // what could not be composed (a missing layer, a loop)
    const Prim* prim(const std::string& path) const;  // "/World/Cube"
    // The bytes of a resolved asset (a file, or a file in a package). False when it cannot be read.
    bool readAsset(const std::string& resolved, std::string& bytes) const;

    // (kept for readAsset)
    std::map<std::string, std::shared_ptr<const ZipReader>> packages_;
    FileReader reader_ = nullptr;
};

// The file's stage; false with `error` when the root layer cannot be read. `readFile` null reads files directly.
// Each prim's opinions are taken in USD's order of strength: its own (the layer and its sublayers), its inherits (each
// class composed where it is, its paths mapped to the prim), then its variants, references and payloads, and last its
// specializes. A class prim named by a layer that a reference brings in is also taken from the referencing layer (an
// implied inherit), stronger than what the reference brings; a specialized class is taken from the composed stage
// first, then from the layer that named it. A reference's or payload's times are its layer offset's, and scaled from
// the referenced layer's time codes a second to the referencing layer's (a sublayer's too, when the layer that has it
// says how many it has). A relocate moves a composed prim (and every path into it) to its target,
// whose own opinions are stronger; opinions at its old path are dropped. Loops and missing classes are noted.
bool openStage(const std::string& path, Stage& out, std::string* error = nullptr, FileReader readFile = nullptr);

// Whether the path names a USD file (by extension: .usd, .usda, .usdc, .usdz).
bool isUsdPath(const std::string& path);

// ---- Writing USDA ----------------------------------------------------------------------------------------------------

// A layer as USDA, as it was read (not composed): its metadata, sublayers and relocates, and each prim with its arcs
// (references, payloads, inherits and specializes, prepended), variant sets and selections, attributes (defaults,
// time samples, connections, metadata) and relationships. What the reader does not keep (dictionaries, splines,
// documentation) is not written.
std::string writeLayer(const Layer& layer);

// A file of a stage written again: its name (relative, '/' between folders) and bytes.
struct LayerFile {
    std::string name, bytes;
};
// Every layer a stage is composed from, kept as layers (not flattened): the root layer named `rootName`, and each
// layer it reaches through sublayers, references and payloads (in files or packages, at any depth, in variants too)
// and each other asset its attributes name (textures) in `folder`, under their own names (made unique; layers as
// .usda), every asset path in them pointing at the copies (relative to the file that names it). Paths of assets that
// cannot be read are made absolute and noted. False with `error` when the root layer cannot be read.
bool collectStageLayers(const std::string& rootPath, const std::string& rootName, const std::string& folder,
                        std::vector<LayerFile>& out, std::vector<std::string>* notes = nullptr, std::string* error = nullptr,
                        FileReader readFile = nullptr);
// The same written to `outPath` (a .usda), the other files in "<its name>_layers" beside it.
bool writeStageLayers(const std::string& rootPath, const std::string& outPath, std::vector<std::string>* notes = nullptr,
                      std::string* error = nullptr);

// Numbers as USDA writes them: the shortest text that reads back as the same double (or float, when `single`).
std::string formatNumber(double v, bool single = false);
// A string quoted for USDA.
std::string quoted(const std::string& s);

}  // namespace montage::usd
