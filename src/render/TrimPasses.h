// Montage — HDR and SDR trim passes (the per-shot trims of Dolby Vision and HDR10+, kept
// as open metadata of Montage's own): a cut graded once (usually in HDR) is delivered to several displays, SDR Rec.709
// at 100 nits, HDR10 at 1000, 600 or 300 nits, HLG, each a trim target of the sequence (Sequence::trimTargets). A
// target maps the master to its space and peak (HDR into SDR as Montage tone maps it; PQ above the target's peak rolled
// off with BT.2390's EETF), then each shot is trimmed for that display: lift, gamma, gain, saturation, a highlight
// roll-off and mid-tone detail, on its code values (Clip::trims, keyframable). A shot is the top picture clip on screen;
// its trim takes in the whole frame, as Dolby Vision's do (titles over it with it). The Program monitor and reference
// output show a target (RenderOptions::trimTarget), and Export delivers one (ExportSettings::trimTarget).
#pragma once

#include <string>
#include <vector>

#include "core/EditOps.h"
#include "core/Model.h"
#include "media/Image.h"

namespace montage {

struct ColorSpace;

// The usual targets: "sdr" (Rec.709, 100 nits), "hdr10-1000", "hdr10-600", "hdr10-300" (PQ) and "hlg".
const std::vector<TrimTarget>& trimTargetPresets();
const TrimTarget* findTrimTarget(const Sequence& s, const std::string& id);
// The space and peak a target's pictures are in (the sequence's own for "" or an unknown target).
const ColorSpace& trimTargetSpace(const Sequence& s, const std::string& id);
// A target's display space with its tone mapping (none for a sequence graded scene-referred, which goes through its
// output transform), or null when it names no space Montage knows.
const ColorSpace* trimTargetDisplay(const Sequence& s, const TrimTarget& t);
double trimTargetPeak(const Sequence& s, const std::string& id);

// A trim's controls: lift, gamma, gain, saturation, highlights, mid_detail, each with its default (no change), and
// peak: the shot's brightest light in nits (0 = the master's peak), which the target's roll-off starts from.
struct TrimControl {
    const char* name;
    const char* label;
    double def, min, max;
};
const std::vector<TrimControl>& trimControls();
Effect makeTrim();  // the defaults
bool isNeutralTrim(const Effect& trim, FrameTime t);

// The shot whose trim a frame takes: the top enabled picture clip on a shown track at t (not an adjustment layer).
const Clip* trimShot(const Sequence& s, FrameTime t);
// Whether a clip has a trim of its own for a target: one with keyframes or a control off its default (one switched
// off counts by its values).
bool hasOwnTrim(const Clip& c, const std::string& target);
// The trim a frame takes for a target: its shot's. Where the shot is a nested sequence (or a multicam clip's angle)
// with no trim of its own for the target and that sequence has a target of the same id, the trim of the nested
// sequence's shot at that moment instead, and so on down: the trims made inside a nested sequence reach the
// sequences it is cut into. `clip` is the clip whose trim it is (null: no shot), `trim` that trim (null: none),
// `local` the frame into that clip, `in` the sequence it is in.
struct ShotTrim {
    const Clip* clip = nullptr;
    const Effect* trim = nullptr;
    FrameTime local = 0;
    const Sequence* in = nullptr;
};
ShotTrim trimFor(const Project& p, const Sequence& s, FrameTime t, const std::string& target);
// Whether a clip (a nested sequence or multicam clip with no trim of its own) shows trims made inside it for a target:
// trimFor finds one made (not a neutral one) at any frame where the clip is the shot.
bool trimsInside(const Project& p, const Sequence& s, const Clip& c, const std::string& target);
// The program frame at t, in the sequence's space (premultiplied), as `target` shows it: in its space and trimmed (by
// trimFor's trim). A sequence graded scene-referred gives its frame in the light it is composited in (`from`): that
// goes through the target's own output transform (worked out for each pixel when `exact`, as deliveries are).
void applyTrimPass(Image& img, const Project& p, const Sequence& s, FrameTime t, const TrimTarget& target,
                   const ColorSpace* from = nullptr, bool exact = false);
// The same with a given trim (null: none) at `local` frames into its shot.
void applyTrim(Image& img, const Sequence& s, const TrimTarget& target, const Effect* trim, FrameTime local,
               const ColorSpace* from = nullptr, bool exact = false);
// The master light an SDR target shows just short of white (Montage's HDR-to-SDR mapping puts it at 98 %): a shot's
// peak is rolled off to it.
constexpr double kSdrHeadroomNits = 280;
// The same for an SDR space: with a BT.2446 method, the light it brings down to white.
double sdrHeadroomNits(const ColorSpace& sdr);
// BT.2390's EETF on PQ code values: the brightest channel rolled off from `fromNits` to `toNits`, hue kept.
void rollOffPq(Image& img, double fromNits, double toNits);

namespace edit {
// Adds a target (a preset's id, or a space and peak of its own); its id is made unique.
Result addTrimTarget(Sequence& s, TrimTarget target);
// Removes one and every clip's trim for it.
Result removeTrimTarget(Sequence& s, const std::string& id);
// How an SDR target is made from the HDR master (render/ColorSpace.h ToneMapping id: "", "bt2446a" or "bt2446c").
Result setTrimTargetToneMapping(Sequence& s, const std::string& id, const std::string& toneMapping);
// Sets controls of a clip's trim for a target (made if need be): at `at` (timeline frame) when the control has
// keyframes (or `keyframe`: one is added there, the first also keeping its value at the clip's start), else its
// value. Unknown controls fail.
Result setTrim(Sequence& s, Id clip, const std::string& target, const std::map<std::string, double>& values, FrameTime at,
               bool keyframe = false);
// The clips' trims for a target back to none (all targets for "").
Result resetTrims(Sequence& s, const std::vector<Id>& clips, const std::string& target);
// A clip's trim for a target on other picture clips (in place of theirs).
Result copyTrim(Sequence& s, Id from, const std::vector<Id>& to, const std::string& target);
// A trim (null: none) for a target on picture clips, in place of theirs (one made in another sequence, say).
Result putTrim(Sequence& s, const std::vector<Id>& to, const std::string& target, const Effect* trim);
}  // namespace edit

}  // namespace montage
