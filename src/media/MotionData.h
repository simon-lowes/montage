// Montage — camera motion data: the gyroscope and accelerometer readings a camera (or a logger beside it) records
// while filming, and stabilisation from them. Read from GoPro's GPMF track (HERO5 on; 360° cameras' data is refused), a CAMM track
// (Camera Motion Metadata, as some cameras and phones write it), Sony's real-time metadata track (rtmd), DJI's
// per-frame metadata track (djmd: the camera's attitude, its lens's distortion and focal length), the record trailer
// Insta360 cameras append to their files, Canon's frame metadata track (cndm), Blackmagic RAW's gyro and accelerometer
// tracks, or a Gyroflow .gcsv log beside the clip (phone loggers). The readings are lined up with the picture by
// correlating them with the camera movement the point tracker measures (media/Tracking.h), which also finds which
// way round the sensor sits and the lens's focal length; integrated into the camera's orientation; and stabilised by
// turning each frame (each row, with a rolling shutter) to a smoothed orientation, the horizon levelled from gravity,
// through the lens's distortion when the camera gives it.
#pragma once

#include <array>
#include <atomic>
#include <string>
#include <vector>

#include "media/Tracking.h"

namespace montage {

// One reading, in the sensor's own axes and order.
struct ImuSample {
    double t = 0;                    // media seconds (from the start of the file's first frame)
    std::array<float, 3> gyro{};     // radians a second
    std::array<float, 3> accel{};    // metres a second squared (zeros when the source has none)
    bool accelOnly = false;          // a reading of the accelerometer alone (merged into the gyro's by readMotionData)
};

// A lens's distortion, in units of its focal length: none (a pinhole), radial (the picture point of the pinhole's
// (x, y) is (x, y) (1 + k1 r² + k2 r⁴ + k3 r⁶), r² = x² + y²) or a fisheye (equidistant, the angle θ off the axis drawn at
// θ (1 + k1 θ² + k2 θ⁴ + k3 θ⁶ + k4 θ⁸) focal lengths from the middle), as the camera's data gives it.
struct GyroLens {
    enum Model { None, Radial, Fisheye } model = None;
    std::array<double, 4> k{0, 0, 0, 0};
    bool empty() const { return model == None; }
};
// Where a camera ray (z forward) lands in the picture, in focal lengths from its middle; false behind the camera (or
// past a fisheye's edge).
bool gyroProject(const GyroLens& lens, double x, double y, double z, double& u, double& v);
// The ray (x, y, z) a point of the picture (in focal lengths from its middle) was seen along (z = 1 but past a
// fisheye's 90°); false when no ray lands there.
bool gyroUnproject(const GyroLens& lens, double u, double v, double& x, double& y, double& z);

struct MotionData {
    std::string source;              // "GoPro GPMF", "CAMM", "Sony rtmd", "DJI djmd", "Insta360", "Canon cndm",
                                     // "Blackmagic RAW", ".gcsv log"
    std::vector<ImuSample> samples;  // in time order
    bool hasAccel = false;
    double readout = -1;             // seconds the sensor takes to read a frame out, top to bottom, when the data says (-1 not)
    bool steadiedInCamera = false;   // the camera turned its picture to steady it (GPMF's image orientation, IORI; the
                                     // electronic stabilisation DJI, Insta360 and Canon cameras note)
    double focal = 0;                // the lens's focal length in frame widths, when the data gives it (0 not)
    GyroLens lens;                   // its distortion, when the data gives it
    // The camera's orientation readings (w, x, y, z; camera to world) when the data gives those rather than the gyro's
    // (DJI): turned into the gyro readings between them once read.
    std::vector<std::pair<double, std::array<double, 4>>> attitude;
    double rate() const;             // readings a second
};

// The motion data for a video file: its GPMF, CAMM, rtmd, djmd, cndm or Blackmagic RAW motion track, or its Insta360
// trailer (when it has several, the one with the most gyro readings), else a .gcsv beside it with the same name. False
// (and why) when there is none.
bool readMotionData(const std::string& videoPath, MotionData& out, std::string* error = nullptr);
// Whether the file has any (cheap: looks for the track or the file only).
bool hasMotionData(const std::string& videoPath);

// The parsers, for one payload each (exposed for tests).
// GPMF (KLV): the GYRO and ACCL streams of a payload covering [t0, t1), their samples spread evenly over it.
bool parseGpmf(const uint8_t* data, size_t size, double t0, double t1, MotionData& out);
// CAMM: one sample (gyro, acceleration or exposure) at time t.
bool parseCamm(const uint8_t* data, size_t size, double t, MotionData& out);
// Sony's rtmd: one frame's sample (its 28-byte header, then local tags), its gyro and accelerometer readings spread
// evenly over [t0, t1); its zero-rate offset taken off; the readout.
bool parseRtmd(const uint8_t* data, size_t size, double t0, double t1, MotionData& out);
// DJI's djmd (protocol buffers): the clip's own metadata (its lens's distortion and focal length in pixels of a frame
// `width` wide, the readout, whether the camera stabilised the picture) in the first sample; each frame's attitude
// readings, spread over the frame [t0, t1) from its offset, turned into the gyro readings between them.
bool parseDjmd(const uint8_t* data, size_t size, double t0, double t1, int width, MotionData& out);
// Canon's cndm: one frame's acquisition metadata (KLV sets of local tags), its gyro (degrees a second) and
// accelerometer (g) readings spread evenly over [t0, t1); the readout; whether the camera stabilised the picture.
bool parseCndm(const uint8_t* data, size_t size, double t0, double t1, MotionData& out);
// Blackmagic RAW: one reading (gyro "mogy", radians a second; accelerometer "moac", m/s²) at time t.
bool parseBrawImu(const uint8_t* data, size_t size, double t, MotionData& out);
// Insta360: the trailer at the end of a whole file's bytes (its metadata and gyro records); false when there is none.
// With the clip's length (seconds) known, a trailer holding more than ten thousand readings a second of it (and a
// minute over) is refused: no camera reads its gyro that often, and each reading kept takes twice its bytes.
bool parseInsta360(const uint8_t* data, size_t size, MotionData& out, std::string* error = nullptr, double clipSeconds = 0);
// The same read from the end of file `path` in pieces (its gyro readings a mebibyte at a time, never the whole
// trailer at once); `largest`, if given, is set to the most bytes it held at once.
bool parseInsta360File(const std::string& path, MotionData& out, std::string* error = nullptr, double clipSeconds = 0,
                       size_t* largest = nullptr);
// Gyroflow's CSV log (version 1.x): its scales and readout (a readout in another direction than top to bottom is not
// used); its orientation line is not needed (the axes are found by syncMotionData).
bool parseGcsv(const std::string& text, MotionData& out, std::string* error = nullptr);

// How the readings line up with the picture.
struct GyroSync {
    double offset = 0;                 // seconds added to a picture's time to find its readings
    std::array<int, 3> axis{0, 1, 2};  // the sensor channel for the camera's x (right), y (down), z (forward) axes
    std::array<int, 3> sign{1, 1, 1};
    double focal = 0;                  // the lens's focal length in frame widths (0 not measured)
    double readout = -1;               // seconds to read a frame out, when known otherwise (-1: the data's, if it says)
    double score = 0;                  // how well they matched (0..1)
};
// Finds the offset (within ±searchSeconds), the axes and the focal length from the tracked camera movement; false
// (and why) when they do not match well enough to trust.
bool syncMotionData(const MotionData& d, const CameraMotion& tracked, GyroSync& out, std::string* error = nullptr,
                    double searchSeconds = 2.0, const std::atomic<bool>* cancel = nullptr);

// Measures the focal length again from points followed between a dozen pairs of frames in [from, to): the ones that
// turned furthest, the turn between them from the data. The movement the tracker measures is a mean over the picture,
// which overstates the focal length by an amount that depends on where the points are; this is exact for a camera that
// only turns. False when too few points could be followed.
bool refineGyroLens(const std::string& videoPath, const MotionData& d, GyroSync& sync, double fps, double from, double to,
                    std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr);

// The camera's orientation over a stretch of the picture, from synced readings: what a Stabilize effect keeps.
struct GyroPath {
    std::string source;
    double fps = 0;        // the picture's frame rate
    double start = 0;      // media seconds of the first sample (a picture time)
    int perFrame = 2;      // samples a frame
    double focal = 0;      // frame widths
    double readout = -1;   // seconds, from the data (-1 not known)
    GyroLens lens;         // the lens's distortion, from the data
    struct Sample {
        std::array<double, 4> q{1, 0, 0, 0};  // camera to world (w, x, y, z); the first is the identity
        std::array<double, 3> up{0, 0, 0};    // the way up (against gravity) in the camera's axes, unit (zeros unknown)
    };
    std::vector<Sample> samples;
};
GyroPath gyroPath(const MotionData& d, const GyroSync& sync, double fps, double from, double to, int perFrame = 2);
std::string gyroPathToString(const GyroPath& p);
bool gyroPathFromString(const std::string& s, GyroPath& p);
// Only its header (cheap): where the data came from, the focal length and the lens's distortion.
bool gyroPathSummary(const std::string& s, std::string& source, double& focal, GyroLens* lens = nullptr);
// The lens's field of view across a frame (degrees), through its distortion.
double gyroFieldOfView(double focal, const GyroLens& lens = {});

// Stabilising from a path: for each frame, the rotation from the stabilised view to the camera at the middle of the
// frame and the camera's turning speed then (radians a frame, camera axes), for rolling shutter.
struct GyroCorrection {
    std::array<double, 9> r{1, 0, 0, 0, 1, 0, 0, 0, 1};  // row-major: camera ray = r * view ray
    std::array<double, 3> spin{0, 0, 0};
};
struct GyroStabilizeSettings {
    double smoothSeconds = 1.5;  // 0 holds the first frame's view
    double horizon = 0;          // 0..1: how far the horizon is levelled
    double offset = 0;           // seconds more than the sync found
};
// How the stabilised picture is drawn when the path has the lens's distortion: removed (straight lines straight) or
// kept (the lens's own look, steadied).
enum class GyroLensOutput { Removed, Kept };
std::vector<GyroCorrection> gyroCorrections(const GyroPath& p, const GyroStabilizeSettings& s);
// Where output pixel (x, y) (centred, in frame widths, before zoom) is found in the source frame (centred, in widths),
// with `readout` frames between the top and bottom rows read, through the lens's distortion; false when it is behind
// the camera.
bool gyroSourcePoint(const GyroCorrection& c, double focal, double readout, double aspect, double x, double y, double& sx,
                     double& sy, const GyroLens& lens = {}, GyroLensOutput output = GyroLensOutput::Removed);
// The turn a camera ray takes `dt` frames from the middle of the frame (row-major; camera ray then = it * ray).
std::array<double, 9> gyroTurnAt(const GyroCorrection& c, double dt);
// The zoom that keeps every frame covered.
double gyroZoom(const std::vector<GyroCorrection>& cs, double focal, double readout, double aspect, const GyroLens& lens = {},
                GyroLensOutput output = GyroLensOutput::Removed);

}  // namespace montage
