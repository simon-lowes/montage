// Montage — layered vector artwork, SVG and PDF: a designer's file brought in with each layer a clip of its own, on a
// track of its own, and its text as titles that can be edited. A layer is media of its own, named "dir/art.svg#layer=2"
// (as a layered PSD file's are): the drawing at its size with only that layer drawn (ThorVG), its text left out (the
// titles draw it). An SVG's layers are the drawn elements at its top (a layer by its inkscape:label); a PDF's are its
// optional content groups (the PDF is read into SVG here, media/Pdf.h).
#pragma once

#include <string>
#include <vector>

#include "core/Model.h"

namespace montage {

struct VectorArtLayer {
    int index = 0;  // bottom first
    std::string name;
    bool visible = true;  // hidden layers come in disabled
};

bool isLayeredVectorFile(const std::string& path);  // .svg or .pdf
bool parseVectorLayerPath(const std::string& path, std::string& file, int& layer);
std::string vectorLayerPath(const std::string& file, int layer);

// The drawing's layers, bottom first. False with why when it cannot be read.
bool readVectorLayers(const std::string& file, std::vector<VectorArtLayer>& layers, std::string* error = nullptr);
// The drawing as SVG markup: only layer `layer` (shown even when the file hides it; -1 for all as the file has them),
// without its text when `withoutText`.
bool vectorLayerSvg(const std::string& file, int layer, bool withoutText, std::string& svg, std::string* error = nullptr);

// Brings the drawing in as a sequence its size: a still per layer (in a bin "<name> Layers"), each on a track of its
// own bottom up named for it (hidden layers' clips disabled), and each layer's text as titles (font, size, colour and
// place as the file has them) on a track right above it, `seconds` long. Returns the media ids made (the sequence's
// last); empty with `error` when the file cannot be read or has no layers.
std::vector<Id> importVectorLayers(Project& p, const std::string& file, double seconds = 5, std::string* error = nullptr);

}  // namespace montage
