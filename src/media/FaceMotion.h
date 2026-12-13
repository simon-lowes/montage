// Montage — a face over time, from its mesh on each frame (media/FaceMesh.h): how open its eyes are and where they look,
// the blinks and the turns of the eyes found in a shot, and the mesh steadied between frames, so that what is drawn from
// it (Face Shape, Look at Lens, Lip Sync) does not shimmer with the fit's own frame-to-frame noise. The head's movement is
// kept as each frame's fit has it (a whole-mesh fit, hardly noisy at all); only each point's place on the face is
// smoothed over the frames either side, less where it moves more than the noise (a blink, a glance), so neither is
// lagged or flattened.
#pragma once

#include <vector>

#include "FaceMesh.h"

namespace montage {

// How open an eye is (`left`: the eye the picture shows on the right): the gap between its lids over its width, about
// 0.3 open and under 0.1 shut.
double eyeOpenness(const FaceMesh& m, bool left);
// Where the eyes look, in degrees from straight ahead out of the head: to the picture's right and up, the two eyes'
// mean (from each iris's place between the eye's corners and lids, its eyeball's radius taken as 0.4 of the eye's width).
void eyeGaze(const FaceMesh& m, double& right, double& up);

struct Blink {
    int first = 0, last = 0;  // the frames it is shut (or nearly)
    int deepest = 0;          // the frame it is most shut
};
// The blinks in a run of a face's frames (`openness`: both eyes' mean, eyeOpenness): the runs of frames where it is
// under half the shot's usual (its median), no longer than `longest` frames (longer is the eyes shut, not a blink).
std::vector<Blink> findBlinks(const std::vector<double>& openness, int longest = 12);

// The frames where the eyes turn to look somewhere else (`right`, `up`: eyeGaze per frame): where the mean over the
// three frames from it differs from the mean over the three before by at least `degrees`, the largest such change of
// those near each other.
std::vector<int> findGazeTurns(const std::vector<double>& right, const std::vector<double>& up, double degrees = 8);

struct MeshSteadying {
    int radius = 12;      // frames either side
    double noise = 1.5;   // pixels (on the face as big as the first frame's): a point moving more than this is moving
};
// A face's meshes over its frames (one face, the same one each frame, all valid) steadied in place.
void steadyMeshes(std::vector<FaceMesh>& frames, const MeshSteadying& s = {});

// The faces on frame `middle` of a run of frames (each frame's faces' meshes, as fitted), each steadied by the same face
// on the frames either side: followed out from the middle, on each frame the face nearest where it was on the one
// before, if within a third of its width (else it is not followed further that way).
std::vector<FaceMesh> steadyFacesAt(const std::vector<std::vector<FaceMesh>>& frames, size_t middle, const MeshSteadying& s = {});

}  // namespace montage
