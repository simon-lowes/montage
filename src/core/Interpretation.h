// Montage — Interpret Footage: how a video file is read, set once on the media item for every clip
// made from it.
//  - Frame rate: each of the file's frames is shown for 1/fps of a second, so high-frame-rate footage plays as smooth
//    slow motion and 25 fps material conforms to 23.976; its sound conforms with it (varispeed, or pitch kept).
//  - Pixel aspect: the file's own replaced, for anamorphic footage that is not flagged (or flagged wrongly).
//  - Alpha: read as straight (the file's way) or premultiplied, ignored, or inverted.
//  - Fields: the file's flags overridden, to deinterlace footage flagged progressive or leave alone footage that is not
//    interlaced at all.
//  - Pulldown removed: 2:3 pulldown (film or 23.976 footage carried as 29.97 or 30 frame video) undone, its fields woven
//    back into the original frames (media/Pulldown.h), so it plays at 23.976 or 24 with no combing and no repeats.
//    The cadence is given stretch by stretch (a video edit made after the pulldown breaks it and starts another).
//  - Camera RAW (stills and CinemaDNG runs): exposure in stops, white balance as the light's temperature and tint
//    (or as shot), highlight recovery and a half-size decode for speed, as a camera RAW panel and a photo developer
//    develop them.
//  - Chroma siting: where a subsampled picture's colour samples sit, when the file does not say or says wrongly:
//    "left" (beside the left luma sample of each pair, as Rec. 601 and 709 site 4:2:2 and MPEG-2 and H.264 site
//    4:2:0 across), "center" (midway between, as JPEG and MPEG-1 do) or "topleft" (on the top left sample, as
//    Rec. 2020 sites 4:2:0). Untagged 4:2:2 is otherwise read as "left" and untagged 4:2:0 as centred.
//  - Orientation: turned and mirrored as the file asks, or turned alone, as clips filmed mirrored were shown before
//    Montage mirrored them (a project saved then keeps them so).
//  - Sound: each stretch of it at the time the file says, or laid end to end from its start, as it was read before
//    Montage looked at those times (a project saved then keeps it so where it makes a difference).
// Like an image sequence's rate, the interpretation travels with the media path, after a separator no file name holds,
// so everything that opens media by path (decoders, the frame and audio caches, thumbnails, waveforms, proxies and
// analysis) reads it the same way: "clip.mov\x1d" "fps=24,1;file=120,1;par=2;alpha=ignore;fields=upper;pitch=1".
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Model.h"

namespace montage {

struct Interpretation {
    Rational fps{0, 1};      // the rate its frames play at; 0 = the file's
    Rational fileFps{0, 1};  // the file's own rate (kept with `fps`)
    double par = 0;          // pixel aspect ratio; 0 = the file's
    std::string alpha;       // "" as the file says (straight), "premultiplied", "ignore", "invert"
    std::string fields;      // "" as the frames are flagged, "progressive", "upper" (top field first), "lower"
    std::string chroma;      // chroma siting: "" as the file says, "left", "center", "topleft"
    std::string orientation;  // "" as the file asks, "turned" without its mirroring
    std::string sound;        // "" at the times the file gives, "joined" end to end whatever they are
    // Pulldown removed (media/Pulldown.h): each stretch of the cadence as "frame:position:order" (the file frame it starts
    // at, that frame's place in the cadence, 0 A A, 1 B B, 2 B C, 3 C D, 4 D D or v for video with none, and t for the top
    // field first or b), then ":2332", ":2224" or ":euro" for a cadence other than 2:3 (its places counted the same way,
    // from 0, the frame where its first picture's first field is),
    // joined by commas, as "0:0:t,1873:2:t"; "" none.
    std::string pulldown;
    bool keepPitch = false;  // conformed sound keeps its pitch (time-stretched) rather than playing at the new speed
    double rawExposure = 0;     // stops
    double rawTemperature = 0;  // the light's colour temperature in kelvin; 0 = the camera's white balance (as shot)
    double rawTint = 0;         // + towards magenta, - towards green
    std::string rawHighlights;  // "" clipped, "blend", "rebuild"
    bool rawHalf = false;       // decoded at half size (faster)
    bool rawNoOpcodes = false;  // a DNG's opcode lists (its lens and sensor corrections) left unapplied
    // Stereoscopic 3D: how the two eyes are packed in each frame ("" as the file says, "none" not stereo, "sbs" side
    // by side at full size, "sbs_half" squeezed side by side, "tb" top and bottom, "tb_half" squeezed top and bottom),
    // whether the eyes are the other way round, and which eye is read (0 left, 1 right; set by the renderer).
    std::string stereo;
    bool swapEyes = false;
    int eye = 0;
    // One layer (AOV) of a multi-layer OpenEXR, read with OpenEXR (media/Exr.h); "" the main picture. Set per clip by
    // the renderer, as the eye is.
    std::string layer;
    // A JPEG with a gain map (media/GainMap.h) read as its HDR rendition (Rec.2100 PQ) rather than its SDR picture: set
    // when it is imported, and dropped while its colour is interpreted as an SDR space or it is in an SDR sequence.
    bool gainMap = false;
    bool hasRaw() const { return rawExposure != 0 || rawTemperature > 0 || rawTint != 0 || !rawHighlights.empty() || rawHalf || rawNoOpcodes; }
    bool empty() const {
        return !conformed() && par <= 0 && (alpha.empty() || alpha == "straight") && fields.empty() && chroma.empty() && orientation.empty() && sound.empty() &&
               pulldown.empty() && !hasRaw() && stereo.empty() && !swapEyes && eye == 0 && layer.empty() && !gainMap;
    }
    // Whether the pictures are read as the file has them (its sound may not be), so their packets can be copied.
    bool picturesAsFile() const {
        Interpretation i = *this;
        i.sound.clear();
        return i.empty();
    }
    bool conformed() const { return fps.valid() && fileFps.valid() && !(fps == fileFps); }
    // Seconds of the file per second of media time (the new rate over the file's); 1 when not conformed.
    double timeScale() const { return conformed() ? fps.toDouble() / fileFps.toDouble() : 1.0; }
    bool operator==(const Interpretation&) const = default;
};

// The interpretation a media path carries. False (and `out` left empty) for a path without one.
bool parseInterpretation(const std::string& path, Interpretation& out);
// `path` without its interpretation: the file (or image sequence, or Photoshop layer) as it is.
std::string uninterpretedPath(const std::string& path);
// `path` read with `i` (any interpretation it carried replaced; none when `i` is empty).
std::string interpretedPath(const std::string& path, const Interpretation& i);
// The interpretation a media item is read with.
Interpretation interpretationOf(const MediaItem& m);

// Names for the choices, as the dialog, the project file and MCP use them.
bool validAlphaMode(const std::string& alpha);
bool validFieldOrder(const std::string& fields);
bool validChromaSiting(const std::string& chroma);  // "", "left", "center", "topleft"
bool validOrientation(const std::string& orientation);  // "", "turned"
bool validSoundTiming(const std::string& sound);        // "", "joined"
// The cadences pulldown is removed from, each a cycle of pictures spread over fields: 2:3 (A A, B B, B C, C D, D D),
// 2:3:3:2 (A A, B B, B C, C C, D D: only the third frame mixed), 2:2:2:4 (A A, B B, C C, D D, D D: none mixed), all
// four pictures to five frames (29.97 or 30 from 23.976 or 24); and Euro pulldown (24 frame film as 25 frame video: two
// fields a picture but every twelfth's three, so 24 pictures to 25 frames, half of them of two pictures' fields).
enum class PulldownCadence { TwoThree, TwoThreeThreeTwo, TwoTwoTwoFour, Euro };
// Each picture's fields in one cycle, in order (Euro: 2 x 11, 3, 2 x 11, 3).
const std::vector<int>& pulldownFieldCounts(PulldownCadence c);
// The file frames in one cycle (its fields over two): 5, or 25 for Euro.
int pulldownCycleFrames(PulldownCadence c);
// The pictures in one cycle: 4, or 24 for Euro.
int pulldownCyclePictures(PulldownCadence c);
// "2:3", "2:3:3:2", "2:2:2:4" or "euro", and back (false for none of them).
std::string pulldownCadenceName(PulldownCadence c);
bool parsePulldownCadence(const std::string& name, PulldownCadence& out);

// One stretch of a cadence (Interpretation::pulldown).
struct PulldownStretch {
    int64_t start = 0;     // the file frame it starts at
    int position = 0;      // that frame's place in the cadence: 0 A A, 1 B B, 2 B C, 3 C D, 4 D D (2:3; under its cycle's
                           // frames for the others); -1 video with no pulldown ("v": one frame a cycle left out, so it
                           // keeps time)
    bool topFirst = true;  // the top field first (the cadence's fields counted from it)
    PulldownCadence cadence = PulldownCadence::TwoThree;
    bool operator==(const PulldownStretch&) const = default;
};
// The stretches a pulldown value lists, in order; false for a value that is not one (empty for ""), or one whose
// stretches mix Euro pulldown with the others (a file has the one rate).
bool parsePulldown(const std::string& value, std::vector<PulldownStretch>& out);
std::string pulldownValue(const std::vector<PulldownStretch>& stretches);
bool validRawHighlights(const std::string& mode);
bool validStereoLayout(const std::string& layout);  // "", "none", "sbs", "sbs_half", "tb", "tb_half", "mv"
// The eyes' packing a media file is read with: the file's own (`detected`, from its stereo metadata) unless the
// interpretation says otherwise; "" for a flat picture.
std::string stereoLayout(const std::string& detected, const Interpretation& i);
// `path` with the right (1) or left (0) eye of a stereoscopic file read from it.
std::string eyePath(const std::string& path, int eye);
// `path` with one layer of a multi-layer OpenEXR read from it ("" the main picture).
std::string layerPath(const std::string& path, const std::string& layer);
// `path` read as a gain-map JPEG's HDR rendition, or its SDR picture.
std::string gainMapPath(const std::string& path, bool hdr);

}  // namespace montage
