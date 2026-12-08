// Montage — volume (field) masks: a sphere, a box or a noise field in the scene's space, selecting each pixel by where
// its point is in 3D. The points come from a depth pass (distance along the view, unprojected through a pinhole camera
// of a set field of view), a position pass (the point's X, Y and Z in red, green and blue) on another track, or the
// picture's estimated depth mapped between a near and a far distance. Every effect's mask has one (`mask.volume*`,
// core/Effects.h maskInfo): the field multiplies the drawn shape, the qualifier and the depth range.
//
// Positions are those of the camera that saw the picture: X right, Y up, Z away from it (a depth pass's distance), so
// the camera is at the origin looking down +Z. A position pass is taken as it comes (a render's world space, say): the
// volume is then placed in that space.
#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "core/Model.h"
#include "media/Image.h"

namespace montage {

// The pictures volume masks read their positions from, set by the compositor around a clip's effects (and a
// compositing graph's nodes): `pass(v)` is the picture on pass track `v` (a V number, 0 the one above the clip's own)
// at the frame, as its source gives it, or null when there is none.
struct VolumePassContext {
    std::function<std::shared_ptr<const Image>(int v)> pass;
};
const VolumePassContext& currentVolumePasses();
class VolumePassScope {
public:
    explicit VolumePassScope(VolumePassContext context);
    ~VolumePassScope();
    VolumePassScope(const VolumePassScope&) = delete;
    VolumePassScope& operator=(const VolumePassScope&) = delete;

private:
    VolumePassContext previous_;
};

// Whether the effect's mask has a volume at t, and whether it reads a pass track (its V number then in `v`) or the
// picture's estimated depth.
bool hasVolumeMask(const Effect& e, FrameTime t);
bool volumeMaskReadsTrack(const Effect& e, FrameTime t, int* v = nullptr);
bool volumeMaskNeedsDepth(const Effect& e, FrameTime t);

// The track (index) pass track `v` of clip `c` names (0: the one above the clip's own), or -1 (none there, the clip's
// own, or a clip not on one of seq's tracks).
int volumePassTrack(const Sequence& seq, const Clip& c, int v);
// The tracks the volume masks of clip `c` (its effects, its colour group's, and its compositing graph's nodes) read
// passes from at sequence time t; with `hiddenOnly`, those to be hidden from the frame.
std::vector<int> volumePassTracks(const Sequence& seq, const Clip& c, FrameTime t, bool hiddenOnly = false);

// A volume's shape at a time.
struct VolumeShape {
    int kind = 0;                        // 0 sphere, 1 box, 2 noise
    double cx = 0, cy = 0, cz = 10;      // its centre
    double radius = 2;                   // a sphere's
    double w = 4, h = 4, d = 4;          // a box's size
    double rx = 0, ry = 0, rz = 0;       // a box's turn (degrees): about X, then Y, then Z
    double soft = 0.5;                   // how far outside it the field falls to 0 (scene units)
    double scale = 1, threshold = 0.5, evolution = 0;  // a noise field's size, the level it starts at and its drift
};
VolumeShape volumeShapeOf(const Effect& e, FrameTime t);
// The field at a point: 1 inside the shape, falling smoothly (smoothstep) to 0 over `soft` beyond its surface; a noise
// field is inside where its value (0..1) reaches the threshold, falling off over soft / scale in value.
double volumeFieldAt(const VolumeShape& s, double x, double y, double z);
// The point a pixel (x, y: pixel centres at +0.5) of a w-wide, h-high picture sees at distance z along the view, through
// a pinhole camera `fovDegrees` across.
void unprojectPixel(double x, double y, int w, int h, double fovDegrees, double z, double out[3]);
// The volume mask's field at each pixel of a w x h picture (row by row), from its pass (currentVolumePasses) or the
// picture's estimated depth (currentDepth); 0 where there is no position.
std::vector<float> volumeMaskField(const Effect& e, FrameTime t, int w, int h);

}  // namespace montage
