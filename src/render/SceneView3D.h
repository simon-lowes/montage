// Montage — what a sequence's 3D scene holds at a frame, to be looked at from a free camera (the 3D Scene View): the
// points and the camera's path the 3D Camera Tracker solved, the camera now, the 3D Layers' cards, models, splats
// (their box), 3D titles standing in the scene, the lights of cards and models, and the scene's Camera clip. Each
// item can be picked where it is seen and moved in the world, the move written as its own parameters (those the
// Inspector shows), so what the view does and what the Inspector does are the same edit.
//
// Things seen through different kinds of camera are in different worlds (render/Layer3D.h shadowWorldOf): "front"
// (their own camera and the scene's Camera clip: the frame at z = 0, a unit a sequence pixel, y up), "solve:<track>"
// (the solve on that track, in its units) and "file:<file>" (a file's camera, in the file's units). One is shown at a
// time.
#pragma once

#include <array>
#include <string>
#include <utility>
#include <vector>

#include "core/Model.h"
#include "render/ModelRender.h"

namespace montage {

struct SceneViewItem {
    enum class Kind { Card, Model, Splats, Title, Light, Camera };
    Kind kind = Kind::Card;
    Id clip = 0;
    int track = -1;   // its video track (0-based)
    Id effect = 0;    // the effect whose parameters place it (a card's 3D Layer; 0: the clip's generator)
    std::string name;  // the clip's
    // Its outline in the world: a card's four corners (the frame's top left, top right, bottom right, bottom left); a
    // box's eight (corner i at x hi when bit 0 is set, y when bit 1, z when bit 2); none for a light or a camera.
    std::vector<std::array<double, 3>> corners;
    std::array<double, 3> at{0, 0, 0};  // its handle: a card's or box's middle, a light's or camera's place
    bool movable = true;                // (a model left where its file puts it is not)
    // A light: of what kind, and the middle and size it is placed about (render/ModelClip.h settingsLight).
    ModelLight::Kind lightKind = ModelLight::Kind::Directional;
    std::array<double, 3> lightMid{0, 0, 0};
    double lightSize = 1;
    // A camera: where it looks, on a picture `pictureWidth` x `pictureHeight`.
    ModelCamera camera;
    double pictureWidth = 0, pictureHeight = 0;
};

struct SceneView3D {
    std::string world;
    std::vector<std::array<double, 3>> points;  // the solve's points (a solve's world)
    std::vector<std::array<double, 3>> path;    // where the solved camera is at each frame it was solved at
    int pathNow = -1;                           // the frame of the path now (-1: not solved here)
    // The camera the scene is seen through at the frame (the solved one, the Camera clip's, or the one in front of
    // the frame a Camera clip left as it is would be), on a picture `pictureWidth` x `pictureHeight`.
    bool haveCamera = false;
    ModelCamera camera;
    double pictureWidth = 0, pictureHeight = 0;
    std::vector<SceneViewItem> items;
    // Bounds of what it holds (the middle of the solve's points, its path, the items and the camera).
    bool bounded = false;
    std::array<double, 3> lo{0, 0, 0}, hi{0, 0, 0};
};

// The worlds that hold something at sequence frame t: "front" first, then each solve, then each file's camera.
std::vector<std::string> sceneViewWorlds(const Project& p, const Sequence& seq, FrameTime t);

// What world `world` holds at t.
SceneView3D sceneView3D(const Project& p, const Sequence& seq, FrameTime t, const std::string& world);

// A free camera orbiting a point: from `distance` away, turned `yaw` about the up axis (0: looking along -z) and
// raised `pitch` (radians), with a vertical field of view of `fov` degrees.
struct SceneOrbit {
    std::array<double, 3> target{0, 0, 0};
    double distance = 2000, yaw = 0.5, pitch = 0.3, fov = 45;
    // The camera on a w x h picture.
    ModelCamera camera(int w, int h) const;
    // Aimed at the middle of what `view` holds, far enough to see it all.
    void frame(const SceneView3D& view);
    // Moved across the picture by (dx, dy) pixels of an h-pixel tall one, with the point it orbits.
    void pan(double dx, double dy, int h);
};

// The item at picture point (x, y) seen through `cam`: the one whose handle or outline is nearest, within `reach`
// pixels (-1: none).
int pickSceneViewItem(const SceneView3D& view, const ModelCamera& cam, double x, double y, double reach = 8);

// Where the ray through picture point (x, y) of `cam` meets the plane through `through` facing the camera (`level`:
// the level one, y = through's y). False when it does not meet it in front of the camera.
bool sceneViewDragPoint(const ModelCamera& cam, double x, double y, const std::array<double, 3>& through, bool level,
                        std::array<double, 3>& out);

// The values of `item`'s parameters (on its effect, at its clip's frame of sequence frame t, as the Inspector sets
// them) that put its handle at `to`: a card's, model's, splats' and Camera clip's Position move it as far as the
// handle moves, a 3D title's Position X and Y as near as they can take it, a light's direction, height and distance
// put it there (its place about what it lights). False with `why` when it cannot be moved.
bool sceneViewMove(const Project& p, const Sequence& seq, FrameTime t, const SceneViewItem& item, const std::array<double, 3>& to,
                   std::vector<std::pair<std::string, double>>& values, std::string* why = nullptr);

}  // namespace montage
