// Montage — the scaler an export converts its rendered pictures with (render/Exporter), shared with Compare Encode
// (render/EncodeCompare), so the sequence an encode is compared with has its chroma made by the same filter, at the
// same sites, as the export made the encode's: the reference then differs from the encode by the encoder's loss alone.
#pragma once

#include <cstdint>

extern "C" {
#include <libavutil/pixfmt.h>
}

struct AVFrame;
struct SwsContext;

namespace montage {

// From 16-bit RGBA (as toRgba16 makes it) at srcW x srcH to `dst` at dstW x dstH: bicubic, accurate rounding, the
// chroma made from every input pixel, sited where `loc` says (left, or top left: the scaler centres it otherwise), and
// coded by `cs`'s matrix (BT.2020's, else BT.709's) in `range`. `cached` is the context from the frame before (kept
// when it fits, freed otherwise); null when the scaler refuses.
SwsContext* exportPictureScaler(SwsContext* cached, int srcW, int srcH, int dstW, int dstH, AVPixelFormat dst,
                                AVChromaLocation loc, AVColorSpace cs, AVColorRange range);

// The exact path instead (media/YcbcrExact.h; ExportSettings::exactYcbcr): 16-bit straight RGBA at `dst`'s own size into
// its Y′CbCr, the matrix `cs` names (BT.601, BT.709, BT.2020, SMPTE 240M or FCC; BT.709 when it names none) in closed
// form at double precision and each code rounded from the formula in `range`. Chroma made at the sites `loc` gives:
// [1 2 1] / 4 about a luma sample it sits on, [1 1] / 2 of the two it sits between (so a flat picture comes out at the
// formula's own codes, and 4:4:4 every pixel). Any planar, semi-planar or packed little-endian Y′CbCr format of 8 to 16
// bits with chroma at full or half size each way, alpha too. False, with nothing written, for
// any other (RGB, big-endian, paletted, float, XYZ): the scaler converts those.
bool exportPictureExact(const uint16_t* rgba, AVFrame* dst, AVChromaLocation loc, AVColorSpace cs, AVColorRange range);

}  // namespace montage
