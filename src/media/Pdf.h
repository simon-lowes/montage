// Montage — PDF artwork (a logo, a layout, a designer's layered drawing) read with no library and turned into SVG for
// ThorVG to draw (media/Vector.h) and for its layers and text to come in on their own (media/VectorLayers.h). The file
// is read object by object (incremental updates' later objects over earlier ones; compressed object streams; Flate
// streams with PNG predictors), its first page's content drawn: paths, fills and strokes (widths, caps, joins, dash
// patterns), clipping, gray, RGB and CMYK colour (and ICC-based colour by its component count), opacity (ExtGState
// ca and CA), forms and images (JPEG as it is; 8-bit gray and RGB, with a soft mask, as PNG). Its optional content
// groups are its layers: each a top-level group named for it (hidden when the file's default view has it off), and
// what is drawn outside any group a layer of its own. Text becomes SVG text: its words (ToUnicode maps, or the font's
// own simple encoding), its font's family and style, size, colour and place, a line of it one text element.
#pragma once

#include <string>

namespace montage {

bool isPdfFile(const std::string& path);  // a .pdf file
// The first page of `file` as SVG markup the page's size (in points). False with why when it cannot be read.
bool pdfToSvg(const std::string& file, std::string& svg, std::string* error = nullptr);

}  // namespace montage
