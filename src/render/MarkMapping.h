// Montage — repair marks through the effects that move a clip's picture. Dust Spot Removal's spots and Paint's strokes
// are marked on the Program monitor, on the picture as it is shown, but are taken out where their effect runs: Dust Spot
// Removal (and Dirt Removal) on the source frame as it is read, before anything else; Paint in its place among the
// clip's effects. Between there and the screen the picture may be steadied (Stabilize, Rolling Shutter Repair),
// reshaped (Lens Correction) or, for 360° footage, turned into a view of the sphere (Reframe 360°). These map a point
// of the picture as shown to the picture the effect works on and back, so a mark lands on the picture detail it was
// put on.
#pragma once

#include "core/Model.h"

namespace montage {

// Where the point (u, v) of clip `c`'s picture as shown at clip-local frame `lt` (fractions of its frame, after its
// effects: what sequenceToClipFrame gives) is in the picture `target` works on (fractions of that picture), back
// through Stabilize, Rolling Shutter Repair and Lens Correction after `target` in the clip's effects, and Reframe 360°
// for an effect run on the source frame. False when the point shows nothing of it (outside the picture, behind a
// VR180 camera).
bool shownToMarkPoint(const Project& p, const Sequence& s, const Clip& c, const Effect& target, FrameTime lt, double u, double v, double& mu,
                      double& mv);
// The other way: where the point (mu, mv) of the picture `target` works on shows (the point the first maps to it,
// found by Newton's method from the nearest of a grid of trials). False when it is not seen.
bool markToShownPoint(const Project& p, const Sequence& s, const Clip& c, const Effect& target, FrameTime lt, double mu, double mv, double& u,
                      double& v);
// The size of the picture `target` works on, in the media's pixels: the clip's frame, or the whole sphere for an effect
// run on the source frame of 360° footage under Reframe 360°.
bool markFrameSize(const Project& p, const Sequence& s, const Clip& c, const Effect& target, double& w, double& h);
// Whether anything moves the picture between `target` and the screen (else the points are the same).
bool marksMoved(const Sequence& s, const Clip& c, const Effect& target);

}  // namespace montage
