// Montage — dynamic HDR metadata as SMPTE ST 2094-60 (colour volume transform application #6, dynamic range
// conversion characterization) carried in MXF as ST 2094-2 describes, and the time labels of render/TimeLabels.h as
// ST 2134 DMS-TLC in the same file.
//
// Application #6 tells equipment converting HDR to SDR (or SDR to HDR) where the grade put things, as five pairs of
// 10-bit code values: the HDR and SDR diffuse white, a reference level (BT.2408's 18 % grey), the HDR level that
// becomes SDR's nominal peak (940), the extended range's bottom (super-black) and the HDR level that becomes the top
// of SDR's extended range. Montage works them out scene by scene from the ST 2094-50 analysis of the export
// (render/AdaptiveHdr.h): each scene's reference white and its gain curve to the SDR rendition (the sequence's SDR
// trim, else Montage's own mapping) give the SDR light every HDR level becomes.
//
// The track file is OP1a: a header partition (closed and complete), one body partition of frame-wrapped DMCVT data
// (MXF-GC Frame-Wrapped DMCVT Data, one element an edit unit holding the application sets that apply to it, each
// set keeping its scene's time interval), a footer partition with the index table, and a random index pack. The file
// package's Data Essence Descriptor names application #6 as its coding and carries a DMCVT Target SubDescriptor (the
// targeted display: the programme's primaries and peak). The material package plays the data track, and with time
// labels a DMS-TLC event track as well (TLCTrack, TLCSequence, a TLCSegment a label with a TLCLabel of TLCMediaCount,
// TLCSourceName, TLCSourceIdentifier and TLCBasicTimecode items, under the TLC Basic Timecode Annotated Profile).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Model.h"
#include "render/TimeLabels.h"

namespace montage {

struct ColorSpace;

// One ST 2094-60 application set (the 10-bit code values of clause 6; -1: the optional anchor is not sent).
struct HdrSdrLevels {
    int64_t start = 0, duration = 1;  // TimeInterval, in the file's edit units
    int width = 1920, height = 1080;  // the processing window: the whole picture
    // The targeted system display: primaries (red, green, blue xy), white xy, peak and black in cd/m².
    double primaries[6] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046};
    double white[2] = {0.3127, 0.3290};
    double maxLuminance = 1000, minLuminance = 0.005;
    int transfer = 1;  // HDRTransferFunction: 0 HLG, 1 PQ
    int range = 0;     // HDRNominalRange: 0 narrow, 1 full
    int hdrDiffuseWhite = 0, sdrDiffuseWhite = 0;
    int hdrReference = -1, sdrReference = -1;
    int hdrForSdrMax = -1;  // HDRLevelForSDRNominalRangeMax (SDRNominalRangeMax is 940)
    int hdrExtendedMin = -1, sdrExtendedMin = -1;      // narrow range only
    int hdrForSdrExtendedMax = -1, sdrExtendedMax = -1;  // narrow range only (both or neither)
    bool operator==(const HdrSdrLevels&) const = default;
};

// The KLV-encoded application set (ST 2094-2 6.1: the DMCVT Application 6 Set's key, a four-byte BER length, local
// tags 36.xx with two-byte lengths) and its reading (false if it is not one, or is cut short; `used`: its bytes).
std::vector<uint8_t> hdrSdrLevelsSet(const HdrSdrLevels& l);
bool parseHdrSdrLevelsSet(const uint8_t* data, size_t size, HdrSdrLevels& l, size_t* used = nullptr);
// What breaks ST 2094-60's rules (clause 6's ranges and 6.5's constraints); empty when it keeps them.
std::vector<std::string> hdrSdrLevelsProblems(const HdrSdrLevels& l);

// A scene's levels from its ST 2094-50 metadata, delivered in `out` (PQ or HLG; narrow range) mastered to `peakNits`.
HdrSdrLevels hdrSdrLevelsOf(const AdaptiveHdr& md, const ColorSpace& out, double peakNits, int width, int height);
// The levels of `s`'s frames [from, to) as an export to `out` delivers them: the ST 2094-50 analysis (the
// sequence's own while it matches, else measured now) scene by scene, each scene's interval counted from `from`.
bool hdrSdrLevelsForRange(const Project& p, const Sequence& s, FrameTime from, FrameTime to, const ColorSpace& out, double peakNits,
                          std::vector<HdrSdrLevels>& scenes, std::string* error = nullptr);

// Writes the track file: `frames` edit units at `rate`, each element holding the sets of `scenes` whose interval
// covers it, and `labels` (none: no time label track) as DMS-TLC.
bool writeDmcvtMxf(const std::string& path, Rational rate, int64_t frames, const std::vector<HdrSdrLevels>& scenes,
                   const std::vector<TimeLabel>& labels, std::string* error = nullptr);

// What such a file holds, as read back.
struct DmcvtTrackFile {
    Rational rate{0, 1};
    int64_t duration = 0;                          // the descriptor's container duration
    int applicationId = -1, applicationVersion = -1;  // the target sub-descriptor's
    std::string coding;                            // the data essence coding label (hex)
    std::vector<std::vector<HdrSdrLevels>> frames;  // each edit unit's sets, in order
    std::vector<TimeLabel> labels;                 // its DMS-TLC track's
};
bool readDmcvtMxf(const std::string& path, DmcvtTrackFile& out, std::string* error = nullptr);
// The time labels of an MXF file's DMS-TLC track (its header metadata's TLCTrack); false if it has none.
bool readMxfTimeLabels(const std::string& path, std::vector<TimeLabel>& labels, std::string* error = nullptr);

}  // namespace montage
