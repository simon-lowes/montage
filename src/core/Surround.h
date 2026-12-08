// Montage — surround layouts and panning: which speakers a sequence mixes
// to, where each sound goes among them, and how the whole folds down to
// stereo for listening on headphones or two speakers.
#pragma once

#include <string>
#include <vector>

#include "Model.h"

namespace montage {

struct Speaker {
    const char* name;      // "L", "R", "C", "LFE", "Ls", "Rs", "Lb", "Rb"; overhead "Ltf", "Rtf", "Ltr", "Rtr", "Lts", "Rts"
    double angle;          // degrees from straight ahead, positive to the right
    bool lfe;
    double loudnessWeight;  // ITU-R BS.1770: 1 at the front, 1.41 round the sides and back, 0 for the LFE
    double elevation = 0;   // degrees above the ear (overhead speakers)
    const char* label = "";  // ITU-R BS.2051 name (positive azimuths to the left): "M+030", "U-045", "LFE1"
};

// The speakers of "stereo", "5.1" (L R C LFE Ls Rs), "7.1" (L R C LFE Lb Rb Ls Rs) and the immersive layouts with
// overhead speakers: "5.1.2" and "5.1.4" (5.1 and two or four above, ITU-R BS.2051 2+5+0 and 4+5+0), "7.1.2" (7.1
// and two above at the sides, as Dolby's bed) and "7.1.4" (4+7+0), in channel order (FFmpeg's). Anything else is stereo.
// "ambix" is first-order ambisonics (core/Ambisonics.h): its four channels W, Y, Z, X are not speakers but the
// sound field, and panning places a sound in it from a direction; "ambix2" to "ambix5" are second to fifth order
// (9, 16, 25 and 36 channels, ACN order, SN3D).
const std::vector<Speaker>& layoutSpeakers(const std::string& layout);
int layoutChannels(const std::string& layout);
// "stereo", "5.1", "7.1", "5.1.2", "5.1.4", "7.1.2", "7.1.4", "ambix", "ambix2", "ambix3", "ambix4", "ambix5"
const std::vector<std::string>& audioLayouts();
bool ambisonicLayout(const std::string& layout);
// An ambisonic layout's order (1 to 5), else 0; and the layout of an order.
int ambisonicOrder(const std::string& layout);
std::string ambisonicLayoutFor(int order);
// A speaker layout's AllRAD decoder for a field of `order` (core/Ambisonics.h allradDecoder): speakers ×
// ambisonicChannels(order) gains, the LFE's none. Empty for stereo and ambisonic layouts.
const std::vector<float>& layoutDecoder(const std::string& layout, int order);
// Whether a layout has overhead speakers, and the same layout without them ("7.1.4" -> "7.1").
bool immersiveLayout(const std::string& layout);
std::string earLevelLayout(const std::string& layout);

// Constant-power gains for a single sound at `angle` degrees, `distance` 0
// (the middle: spread evenly) to 1 (at the speakers: between the two either
// side of it), `height` 0 (at the ear) to 1 (overhead: between the overhead
// speakers, crossfaded at constant power on the way). Layouts without
// overhead speakers keep everything at the ear. The LFE gets nothing.
std::vector<float> panGains(const std::string& layout, double angle, double distance, double height = 0);

// A stereo track's two channels through its panner: the gains of its left
// and right channels into each speaker, and its LFE send (linear, applied
// to (L + R) / sqrt 2). Narrowed, both channels are turned down by up to
// 3 dB, so a sound in both is as loud on one speaker as it was on two.
struct SurroundGains {
    std::vector<float> left, right;
    float lfe = 0;
};
SurroundGains surroundGains(const std::string& layout, const SurroundPan& p);

// ITU-R BS.775 fold-down to stereo: the centre and the surrounds at -3 dB (or the levels given, in dB, -99 leaving
// them out) into their side, the LFE left out (an ambisonic mix is heard through two virtual cardioids, from its
// first order). `in` has the layout's channels; `out` is stereo. In place is not allowed.
void downmixToStereo(const std::string& layout, const float* in, int frames, float* out, double centreDb = -3,
                     double surroundDb = -3);

}  // namespace montage
