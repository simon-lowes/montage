// Montage — 3D camera tracking (Resolve Fusion's Camera Tracker, After Effects' 3D Camera Tracker): the camera that
// filmed a shot, solved from the footage alone. Features are followed through the frames (Shi–Tomasi corners and
// pyramidal Lucas–Kanade, media/Tracking.h, topped up as they leave); two keyframes far enough apart give the first
// cameras (the essential matrix from the eight-point algorithm under RANSAC) and points (triangulated); each further
// keyframe's camera is fitted to the points it sees and new points triangulated; bundle adjustment (Levenberg–Marquardt
// with the Schur complement) refines every keyframe camera, every point and the focal length together, starting from
// several fields of view and keeping the one that fits best; then every frame's camera is fitted to the points. The
// scene's scale and placement are arbitrary until orientScene stands it on its ground.
#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "media/Tracking.h"

namespace montage {

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

// A pinhole camera: a world point X is at R (X - C) in the camera's coordinates (x right, y down, z forward) and at
// f x / z + cx, f y / z + cy in the picture (pixels of the solved size).
struct SolvedCamera {
    bool valid = false;
    std::array<double, 9> R{1, 0, 0, 0, 1, 0, 0, 0, 1};  // row-major, world to camera
    Vec3 C;                                              // where the camera is
    double error = 0;                                    // its RMS reprojection error, pixels
    double focal = 0;  // this frame's focal length (pixels) when the lens zooms; 0: the solve's own
};

struct SolvedPoint {
    Vec3 X;
    int track = 0;      // the feature track it came from
    double error = 0;   // RMS reprojection error, pixels
    int seen = 0;       // frames it is seen in
    int first = 0, last = -1;  // the frames its track spans
};

// A feature followed through frames: its position (pixels) in each frame from `first`.
struct FeatureTrack {
    int first = 0;
    std::vector<Point2> at;
    int last() const { return first + int(at.size()) - 1; }
};

struct CameraSolve {
    int width = 0, height = 0;  // the picture the solve is in (pixels)
    // Pixels: the lens's for every frame, or (a zoom) the first solved frame's, each frame's own in its camera.
    double focal = 0;
    bool zoom = false;  // the focal length was solved for every frame (SolvedCamera::focal)
    double fps = 0, start = 0;  // the frames are at media time start + i / fps
    std::vector<SolvedCamera> cameras;  // one per frame
    std::vector<SolvedPoint> points;
    double error = 0;  // RMS reprojection error over every frame, pixels
    int keyframes = 0;
    bool oriented = false;  // orientScene stood it on its ground (y up)
    // The horizontal field of view the focal length gives, degrees.
    double fieldOfView() const;
    // Frame i's focal length (pixels) and horizontal field of view (degrees): its own for a zoom, else the solve's.
    double focalAt(int frame) const;
    double fieldOfViewAt(int frame) const;
    // The narrowest and widest focal lengths over the solved frames (both `focal` for a lens that does not zoom).
    void focalRange(double& shortest, double& longest) const;
    // Where X is in the picture of frame i (pixels); false when behind the camera or the frame has no camera.
    bool project(int frame, const Vec3& X, Point2& out) const;
};

// What a solve leaves out at a frame: `map` (the analysed picture's width x height, row by row) is more than a half
// where features are not to be used (something moving on its own, masked out); empty or not given: nothing.
// `frame` counts from the solve's first frame, `seconds` is its media time and `picture` the frame as decoded at the
// analysed size.
using SolveLeaveOut = std::function<void(int frame, double seconds, const Frame16& picture, std::vector<float>& map)>;

struct CameraSolveOptions {
    double focal = 0;        // pixels when known (from the lens); 0 = solved
    double fieldOfView = 0;  // or the horizontal field of view, degrees, when known
    // The lens zooms: a focal length solved for every frame (a known focal length or field of view is where it starts).
    bool zoom = false;
    int maxFeatures = 400;
    int minTrackLength = 8;  // frames
    // Where features are not followed (trackFeatures and solveMediaCamera): none are found there, and one that goes
    // there ends.
    SolveLeaveOut leaveOut;
};

using SolveProgress = std::function<void(double fraction, const char* stage)>;

// Solves the camera from feature tracks over `frames` frames of a width x height picture. False with `error` when it
// cannot (too few tracks, no parallax: a camera that only turns or a flat picture that only slides).
bool solveCamera(const std::vector<FeatureTrack>& tracks, int frames, int width, int height, const CameraSolveOptions& options,
                 CameraSolve& out, const SolveProgress& progress = {}, const std::atomic<bool>* cancel = nullptr,
                 std::string* error = nullptr);

// Feature tracks through the media at `path` from `from` to `to` (seconds), at most `maxWidth` pixels wide; `width`,
// `height` and `fps` get the analysed picture's size and the media's rate. None are found or kept where `leaveOut`
// says, or within half the features' spacing of it (a feature that moves there ends; one found after it leaves is a
// new track).
std::vector<FeatureTrack> trackFeatures(const std::string& path, double from, double to, int maxWidth, int maxFeatures,
                                        int& width, int& height, double& fps, const SolveProgress& progress = {},
                                        const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr,
                                        const SolveLeaveOut& leaveOut = {});

// Feature tracks with what `covered` says is left out (frame, position) taken out: a track ends where it is first
// covered, and what is left of it once uncovered again goes on as a track of its own.
std::vector<FeatureTrack> maskFeatureTracks(const std::vector<FeatureTrack>& tracks,
                                            const std::function<bool(int frame, Point2 at)>& covered);

// Both: the camera of the media at `path` between `from` and `to`.
bool solveMediaCamera(const std::string& path, double from, double to, const CameraSolveOptions& options, CameraSolve& out,
                      const SolveProgress& progress = {}, const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// Stands the scene on its ground: the plane most points lie on (RANSAC) among those level enough for a floor (seen by
// a first camera tilted at most 60 degrees; any plane when none is) becomes y = 0 with the cameras above it (y up),
// the origin under the middle of its points, the first camera looking along -z, and the scale such that the first
// camera is `height` above the ground. False (scene unchanged) when no plane holds enough points.
bool orientScene(CameraSolve& s, double height = 1.6);

// The four corners (top left, top right, bottom right, bottom left) of a flat rectangle `width` x `height` (scene units)
// centred on `centre`, lying on the ground (facing up, its top edge away from the first camera) or standing upright
// facing the first camera (`upright`), turned `turn` degrees about its normal.
std::array<Vec3, 4> sceneRectangle(const CameraSolve& s, const Vec3& centre, double width, double height, bool upright, double turn = 0);

// Where the ray through `pixel` of frame `frame` meets the ground of an oriented solve (y = 0, in front of the camera);
// false when it does not (the sky, or the scene is not oriented).
bool groundPoint(const CameraSolve& s, int frame, Point2 pixel, Vec3& out);

// Compact text forms, stored with a clip ("c1" for a lens that does not zoom, as earlier versions wrote it; "c2", each
// frame's focal length too, for a zoom).
std::string cameraSolveToString(const CameraSolve& s);
bool cameraSolveFromString(const std::string& text, CameraSolve& s);

// The camera for other programs: Nuke's .chan (frame, translate, rotate ZXY in degrees, vertical field of view, each
// frame's own for a zoom) and the points as an ASCII PLY. A scene orientScene could not stand on a ground is turned so
// the first camera is y up, looking along -z. (Nuke reads the field of view through the camera's vertical aperture:
// set the aperture to the footage's shape.)
bool writeNukeChan(const CameraSolve& s, const std::string& path, int firstFrame = 1, std::string* error = nullptr);
bool writePointsPly(const CameraSolve& s, const std::string& path, std::string* error = nullptr);

// A model placed in the solved scene, for writeSolveUsda: triangles in the scene's space, of one material.
struct SolvedSceneMesh {
    std::string name;
    std::vector<float> positions, normals;  // 3 a vertex (normals may be empty)
    std::vector<float> uvs;                 // 2 a vertex, top left (0, 0) (may be empty)
    // 3 a vertex, linear (may be empty): written as its display colour, which its material's colour is read from.
    std::vector<float> colors;
    std::vector<uint32_t> indices;          // triangles
    std::array<float, 4> color{0.18f, 0.18f, 0.18f, 1};  // linear base colour and opacity
    float metallic = 0, roughness = 0.5f;
    bool doubleSided = false;
    bool card = false;  // a 3D layer's card (Card_N), not a model (Model_N)
    bool title = false;  // a 3D title's letters (Title_N)
    // Its picture (PNG: sRGB, straight alpha) on its uvs as the material's colour and opacity (empty: none, or the
    // pictures below).
    std::string picture;
    // A picture that changes over the range: each time code where it changes and the PNG file that holds its picture
    // there, held until the next (written as its texture's file's time samples, a file each, read one at a time;
    // empty: `picture` throughout). The files are in `spool`'s folder, removed with the mesh's last copy.
    std::vector<std::pair<double, std::string>> pictures;
    std::shared_ptr<const void> spool;
    // Its place by time code (the solve's frames): the matrix from its own space (positions and normals then in it)
    // to the scene's, row vectors as USD writes them (its first three rows the axes, the fourth where it is). Empty:
    // it stands still, its positions in the scene's space.
    std::vector<std::pair<double, std::array<double, 16>>> motion;
    // Its points and normals in its own space by time code, where they change over the range (written as their time
    // samples, `positions` and `normals` their defaults; empty: those throughout).
    std::vector<std::pair<double, std::vector<float>>> pointSamples, normalSamples;
    // Its triangles and colours by time code, where they change over the range (letters that come and go, or a
    // triangle turned another way): written as the faces' and the display colour's time samples, held from one to
    // the next; `indices` and `colors` their defaults. Each sample's indices index that time code's points.
    std::vector<std::pair<double, std::vector<uint32_t>>> indexSamples;
    std::vector<std::pair<double, std::vector<float>>> colorSamples;
    // Whether it is shown, by time code, where that changes over the range (a frame where it shows nothing): written
    // as its visibility's time samples (empty: shown throughout).
    std::vector<std::pair<double, bool>> shownSamples;
    // A model read from a USD file, written as references to the file's own layers (kept, not flattened: written again
    // beside the scene, or in its package) instead of as a mesh: the file, its top prims referenced (each under the
    // model's own prim, which `motion` places: the file's space to the scene's), and its time codes as the scene's
    // (scene time code = the file's * usdScale * the scene's time codes a second / the file's + usdOffset, as USD
    // times a reference). Empty: the mesh above.
    std::string usdFile;
    std::vector<std::string> usdPrims;
    double usdOffset = 0, usdScale = 1;
};
// The camera, its points and the models placed in its scene as a USD scene (USDA): a camera moving through time codes
// 0, 1, 2... (one a frame, at the footage's frame rate; a 36 mm wide film back), the points as a point cloud and each
// model, 3D layer's card and 3D title as a mesh with a plain material (a card with its uvs as primvars:st), a card's
// picture as its UsdPreviewSurface's texture, a title's colours as its display colour (primvars:displayColor, read by
// its material through a UsdPrimvarReader_float3), a card's or a title's motion as its transform's time samples and a
// title's changing shape as its points' and normals' time samples (its triangles' and colours' too where they change,
// and its visibility's where it is not always shown). Turned as writeNukeChan turns a scene
// with no ground. A model from a USD file (`usdFile`) is an Xform referencing the file's top prims, its layers written
// again as they are (usd::collectStageLayers) in a folder <name>_Model_N. To a .usdz path, a USDZ package: the layer
// first, then the pictures and models' layers (each aligned to 64 bytes; false if that is more than a package holds:
// 4 GiB); to a .usda path, the pictures beside it as <name>_Card_N.png.
// (A zoom's camera has its focal length sampled at each time code too.)
bool writeSolveUsda(const CameraSolve& s, const std::string& path, const std::vector<SolvedSceneMesh>& models = {},
                    std::string* error = nullptr);

}  // namespace montage
