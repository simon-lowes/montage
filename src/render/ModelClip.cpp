#include "ModelClip.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <list>
#include <map>
#include <mutex>
#include <optional>

#include "media/CameraSolve.h"
#include "media/Usd.h"
#include "core/Expression.h"
#include "core/LinearSolve.h"
#include "render/ClipAnalysis.h"
#include "render/ColorSpace.h"
#include "render/Layer3D.h"
#include "render/Title3D.h"
#include "render/Processing.h"
#include "render/Compositor.h"
#include "render/SurfaceInputs.h"

namespace montage {

namespace {

constexpr double kDeg = 3.14159265358979323846 / 180;

const Clip* clipOn(const Track& track, FrameTime t) {
    for (const Clip& c : track.clips)
        if (c.enabled && t >= c.start && t < c.end()) return &c;
    return nullptr;
}

int trackOf(const Sequence& seq, const Clip& c) {
    for (size_t i = 0; i < seq.videoTracks.size(); ++i)
        for (const Clip& k : seq.videoTracks[i].clips)
            if (k.id == c.id) return int(i);
    return -1;
}

// Solves parsed once while their text is the same.
std::shared_ptr<const CameraSolve> parsedSolve(const Clip& c) {
    static std::mutex m;
    static std::list<std::pair<QByteArray, std::shared_ptr<const CameraSolve>>> recent;
    std::string text;
    for (const Effect& e : c.effects)
        if (e.type == "camera_track" && e.enabled) text = e.s("solve");
    if (text.empty()) return nullptr;
    const QByteArray key = QCryptographicHash::hash(QByteArray::fromStdString(text), QCryptographicHash::Md5);
    std::lock_guard lock(m);
    for (auto it = recent.begin(); it != recent.end(); ++it)
        if (it->first == key) {
            recent.splice(recent.begin(), recent, it);
            return it->second;
        }
    auto s = std::make_shared<CameraSolve>();
    if (!cameraSolveFromString(text, *s) || !(s->focal > 0) || s->width <= 0 || s->height <= 0) return nullptr;
    recent.emplace_front(key, s);
    if (recent.size() > 4) recent.pop_back();
    return s;
}

// A rotation turning by Y (turn), then X (tilt), then Z (roll), degrees, as a matrix.
Mat4 turned(double rx, double ry, double rz) {
    auto q = [](double ax, double ay, double az, double deg) {
        const double h = deg * kDeg / 2, s = std::sin(h);
        return std::array<double, 4>{ax * s, ay * s, az * s, std::cos(h)};
    };
    return trsMatrix({0, 0, 0}, q(0, 1, 0, ry), {1, 1, 1}) * trsMatrix({0, 0, 0}, q(1, 0, 0, rx), {1, 1, 1}) *
           trsMatrix({0, 0, 0}, q(0, 0, 1, rz), {1, 1, 1});
}

// The picture on a track as linear Rec.709 light for image-based lighting, at most 512 wide, kept while it is the
// same.
std::shared_ptr<const ModelEnvironment> environmentFrom(const Image& layer, const Sequence& seq) {
    if (layer.empty()) return nullptr;
    const int w = std::min(512, layer.width), h = std::max(1, int(std::lround(double(layer.height) * w / layer.width)));
    std::vector<float> rgb(size_t(w) * size_t(h) * 3);
    const ColorSpace& from = sequenceColorSpace(seq);
    double mtx[9];
    primariesMatrix(from.primaries, Primaries::Bt709, mtx);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int x0 = int(int64_t(x) * layer.width / w), x1 = std::max(x0 + 1, int(int64_t(x + 1) * layer.width / w));
            const int y0 = int(int64_t(y) * layer.height / h), y1 = std::max(y0 + 1, int(int64_t(y + 1) * layer.height / h));
            double s[3] = {0, 0, 0};
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx) {
                    const float* q = layer.at(sx, sy);
                    const float a = q[3] > 1e-6f ? q[3] : 1;
                    for (int k = 0; k < 3; ++k) s[k] += toLinear(from.transfer, q[k] / a);
                }
            const double n = double(x1 - x0) * (y1 - y0);
            const double l[3] = {s[0] / n, s[1] / n, s[2] / n};
            for (int k = 0; k < 3; ++k)
                rgb[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(k)] = float(std::max(0.0, mtx[k * 3] * l[0] + mtx[k * 3 + 1] * l[1] + mtx[k * 3 + 2] * l[2]));
        }
    const QByteArray key = QCryptographicHash::hash(QByteArray(reinterpret_cast<const char*>(rgb.data()), qsizetype(rgb.size() * sizeof(float))),
                                                    QCryptographicHash::Md5);
    static std::mutex m;
    static std::list<std::pair<QByteArray, std::shared_ptr<const ModelEnvironment>>> recent;
    std::lock_guard lock(m);
    for (auto it = recent.begin(); it != recent.end(); ++it)
        if (it->first == key) {
            recent.splice(recent.begin(), recent, it);
            return it->second;
        }
    auto e = std::make_shared<ModelEnvironment>();
    e->width = w, e->height = h, e->rgb = std::move(rgb);
    recent.emplace_front(key, e);
    if (recent.size() > 2) recent.pop_back();
    return e;
}

// A dome light's picture as image light (tinted by its colour), kept while its model is.
std::shared_ptr<const ModelEnvironment> domeEnvironment(const std::shared_ptr<const Model>& model, size_t light) {
    const ModelLightInfo& l = model->lights[light];
    if (l.picture.empty()) return nullptr;
    static std::mutex m;
    struct Kept {
        std::shared_ptr<const Model> model;
        size_t light;
        std::shared_ptr<const ModelEnvironment> env;
    };
    static std::list<Kept> recent;
    std::lock_guard lock(m);
    for (auto it = recent.begin(); it != recent.end(); ++it)
        if (it->model == model && it->light == light) {
            recent.splice(recent.begin(), recent, it);
            return it->env;
        }
    auto e = std::make_shared<ModelEnvironment>();
    e->width = l.pictureWidth, e->height = l.pictureHeight, e->rgb = l.picture;
    for (size_t i = 0; i < e->rgb.size(); ++i) e->rgb[i] *= l.color[i % 3];
    recent.push_front({model, light, e});
    if (recent.size() > 2) recent.pop_back();
    return e;
}

// The file's lights (USD's or glTF's) in the world, placed with the model by `place` (scaling it by `k`), and its dome
// light as image light.
void addFileLights(const std::shared_ptr<const Model>& model, const ModelPose& pose, const Mat4& place, double k, ModelScene& scene) {
    constexpr double kPi = 3.14159265358979323846;
    for (size_t i = 0; i < model->lights.size(); ++i) {
        const ModelLightInfo& l = model->lights[i];
        if (l.node < 0 || size_t(l.node) >= pose.world.size()) continue;
        const Mat4 W = place * pose.world[size_t(l.node)];
        if (l.kind == ModelLightInfo::Kind::Dome) {
            if (scene.environment) continue;  // (one image light)
            scene.environment = domeEnvironment(model, i);
            if (!scene.environment) {  // its colour alone, from all round
                for (int c = 0; c < 3; ++c) scene.ambient[size_t(c)] += l.color[size_t(c)];
                continue;
            }
            // Turned as its node turns about the vertical; its picture's middle faces +z (ours faces -z).
            const std::array<double, 3> x = transformDirection(W, {1, 0, 0});
            scene.environmentRotation = std::atan2(-x[2], x[0]) + kPi;
            scene.environmentIntensity = 1;
            continue;
        }
        ModelLight ml;
        const std::array<double, 3> at = transformPoint(W, {0, 0, 0}), way = transformDirection(W, {0, 0, -1});
        const double wl = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
        ml.position = at;
        if (wl > 0) ml.direction = {way[0] / wl, way[1] / wl, way[2] / wl};
        ml.color = l.color;
        ml.shadows = l.shadows;
        // Intensity: illuminance for a distant light; else what it gives 1 unit away (its luminance times the area
        // it shows, or spread over its whole surface when normalised), the units scaled with the model.
        double intensity = 1;
        const double r = std::max(0.0, l.radius);
        switch (l.kind) {
        case ModelLightInfo::Kind::Distant: {
            const double half = std::clamp(l.angle * kPi / 360, 0.0, kPi), s2 = std::sin(half) * std::sin(half);
            intensity = l.normalize || half == 0 ? 1 : half <= kPi / 2 ? kPi * s2 : (2 - s2) * kPi;
            break;
        }
        case ModelLightInfo::Kind::Point: break;
        case ModelLightInfo::Kind::Sphere: intensity = r == 0 ? 1 : l.normalize ? 0.25 : kPi * r * r; break;
        case ModelLightInfo::Kind::Rect: intensity = l.normalize ? 1 : std::max(0.0, l.width * l.height); break;
        case ModelLightInfo::Kind::Disk: intensity = l.normalize ? 1 : kPi * r * r; break;
        case ModelLightInfo::Kind::Cylinder: intensity = l.normalize ? 1 / kPi : 2 * r * std::max(0.0, l.length); break;
        case ModelLightInfo::Kind::Dome: break;
        }
        if (l.kind == ModelLightInfo::Kind::Distant) {
            ml.kind = ModelLight::Kind::Directional;
            ml.intensity = intensity;
        } else {
            ml.intensity = intensity * k * k;
            const bool face = l.kind == ModelLightInfo::Kind::Rect || l.kind == ModelLightInfo::Kind::Disk;
            if (face || l.coneAngle < 180) {  // (a rect or disk lights the side it faces)
                ml.kind = ModelLight::Kind::Spot;
                ml.outerCone = std::clamp(std::min(l.coneAngle, face ? 89.0 : 180.0), 0.1, 179.0) * kDeg;
                ml.innerCone = face && l.coneAngle >= 180 ? 0 : ml.outerCone * (1 - std::clamp(l.coneSoftness, 0.0, 1.0));
            } else {
                ml.kind = ModelLight::Kind::Point;
            }
        }
        scene.lights.push_back(ml);
    }
}

// How much a model or splat clip scales its file: 1 seen through a file's camera, its scale (%) in a solved scene,
// else its size (pixels) across its largest extent.
double clipScale(const Effect& g, FrameTime lt, long mode, const std::array<double, 3>& lo, const std::array<double, 3>& hi) {
    if (mode == 2) return 1;
    if (mode == 1) return g.p("scale", lt, 100) / 100;
    return g.p("size", lt, 400) / std::max({1e-9, hi[1] - lo[1], hi[0] - lo[0], hi[2] - lo[2]});
}

// Where it puts its file in the world: centred on the bounds (standing on their bottom in a solved scene when asked),
// scaled by k, turned and moved; where the file has it when seen through a file's camera.
Mat4 clipPlace(const Effect& g, FrameTime lt, long mode, double k, const std::array<double, 3>& lo, const std::array<double, 3>& hi) {
    if (mode == 2) return identity4();
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    const bool stand = mode == 1 && P("stand", 1) > 0.5;
    const Mat4 centre = trsMatrix({-k * (lo[0] + hi[0]) / 2, -k * (stand ? lo[1] : (lo[1] + hi[1]) / 2), -k * (lo[2] + hi[2]) / 2}, {0, 0, 0, 1}, {k, k, k});
    return trsMatrix({P("pos_x", 0), P("pos_y", 0), P("pos_z", 0)}, {0, 0, 0, 1}, {1, 1, 1}) * turned(P("rot_x", 0), P("rot_y", 0), P("rot_z", 0)) * centre;
}

// Camera `camera_index` (1-based) of `model` posed by `pose` at `sec`, on the sequence's picture scaled by `scale`.
bool fileCameraOf(const Model& model, const ModelPose& pose, double sec, const std::string& file, const Effect& g, FrameTime lt,
                  const Sequence& seq, double scale, ModelCamera& cam, std::string* error) {
    const int index = int(std::lround(g.p("camera_index", lt, 1))) - 1;
    std::array<double, 3> at;
    std::array<std::array<double, 3>, 3> axes;
    if (index < 0 || size_t(index) >= model.cameras.size() || !modelCameraPlace(pose, model.cameras[size_t(index)], at, axes)) {
        if (error) *error = model.cameras.empty() ? file + " has no camera" : file + " has no camera " + std::to_string(index + 1);
        return false;
    }
    const ModelCameraInfo& fc = model.cameras[size_t(index)];
    // Rows: right, down and ahead.
    cam.R = {axes[0][0], axes[0][1], axes[0][2], -axes[1][0], -axes[1][1], -axes[1][2], -axes[2][0], -axes[2][1], -axes[2][2]};
    cam.C = at;
    double f, cx, cy;
    modelCameraLens(fc, sec, seq.width, seq.height, f, cx, cy);
    cam.screen = {f * scale, 0, cx * scale, 0, f * scale, cy * scale};
    cam.nearZ = std::max(1e-6, fc.nearClip);
    return true;
}

// The video track whose solved camera an effect `g` on a clip on `track` uses at t (its local time `lt`).
int cameraTrackOf(const Sequence& seq, size_t track, const Effect& g, FrameTime lt, FrameTime t) {
    const int v = int(std::lround(g.p("camera_track", lt, 0)));
    if (v > 0) return v - 1 < int(seq.videoTracks.size()) && v - 1 != int(track) ? v - 1 : -1;
    for (int k = int(track) - 1; k >= 0; --k)
        if (const Clip* f = clipOn(seq.videoTracks[size_t(k)], t); f && parsedSolve(*f)) return k;
    return -1;
}

// The camera in front of the frame with a field of view `fov` (degrees across its width): the plane z = 0 at one
// sequence pixel a unit, y up, the camera on +z looking back.
void frontCamera(const Sequence& seq, double fov, double scale, ModelCamera& cam) {
    const double SW = seq.width, SH = seq.height;
    const double f = (SW / 2) / std::tan(std::clamp(fov, 1.0, 170.0) * kDeg / 2);
    cam.R = {1, 0, 0, 0, -1, 0, 0, 0, -1};
    cam.C = {0, 0, f};
    cam.screen = {f * scale, 0, SW / 2 * scale, 0, f * scale, SH / 2 * scale};
    cam.nearZ = 1;
}

// The camera a model, splat or 3D layer (`g`, on clip `c`) is seen through at t: its own in front of the frame (mode
// 0), the one the 3D Camera Tracker solved (1; `onGround`: whether that scene has a ground, at y = 0), one in the file
// named for the camera (2), moving as that file's first animation moves it, or the scene's Camera clip (3).
bool clipCamera(const Project& p, const Sequence& seq, const Clip& c, const Effect& g, FrameTime t, double scale, int ti, long mode,
                ModelCamera& cam, double& groundY, bool& onGround, std::string* error) {
    const FrameTime lt = t - c.start;
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    const bool solved = mode == 1, fileCamera = mode == 2;
    onGround = true;
    if (solved) {
        const int ct = ti >= 0 ? cameraTrackOf(seq, size_t(ti), g, lt, t) : -1;
        const Clip* footage = ct >= 0 ? clipOn(seq.videoTracks[size_t(ct)], t) : nullptr;
        const std::shared_ptr<const CameraSolve> solve = footage ? parsedSolve(*footage) : nullptr;
        const int frame = solve ? cameraSolveFrame(seq, *footage, *solve, t - footage->start) : -1;
        if (frame < 0 || !solve->cameras[size_t(frame)].valid) {
            if (error) *error = "The 3D Camera Tracker's camera is not solved here (on the footage below the model, or the track named)";
            return false;
        }
        const SolvedCamera& sc = solve->cameras[size_t(frame)];
        cam.R = sc.R;
        cam.C = {sc.C.x, sc.C.y, sc.C.z};
        // The solve's picture (pixels of its size) to the footage's frame (fractions), then to the sequence through the
        // footage's transform, then to the output.
        double x0, y0, x1, y1, x2, y2;
        if (!clipFrameToSequence(p, seq, *footage, t, 0, 0, x0, y0) || !clipFrameToSequence(p, seq, *footage, t, 1, 0, x1, y1) ||
            !clipFrameToSequence(p, seq, *footage, t, 0, 1, x2, y2)) {
            if (error) *error = "The footage with the solved camera has no picture here";
            return false;
        }
        const double fu = solve->focalAt(frame) / solve->width, fv = solve->focalAt(frame) / solve->height;  // (a zoom's: this frame's)
        // seq = (x0, y0) + (x1 - x0) u + (x2 - x0) v, with u = fu X + 0.5 and v = fv Y + 0.5.
        cam.screen = {(x1 - x0) * fu * scale, (x2 - x0) * fv * scale, (x0 + (x1 - x0) * 0.5 + (x2 - x0) * 0.5) * scale,
                      (y1 - y0) * fu * scale, (y2 - y0) * fv * scale, (y0 + (y1 - y0) * 0.5 + (y2 - y0) * 0.5) * scale};
        cam.nearZ = 1e-3;
        groundY = 0;
        onGround = solve->oriented;  // (a scene not stood on its ground has no ground to catch shadows)
    } else if (fileCamera) {
        const std::string file = g.s("camera_file");
        const std::shared_ptr<const Model> model = file.empty() ? nullptr : cachedModel(file, error);
        if (!model) {
            if (error && file.empty()) *error = "Choose the file to take the camera from";
            return false;
        }
        // At the clip's time sped up, offset and looped as the model's animation is, so it keeps step with it.
        double sec = lt / seq.fpsValue() * P("anim_speed", 100) / 100 + P("anim_offset", 0);
        const double d = model->animations.empty() ? 0 : model->animations[0].duration;
        if (P("loop", 1) > 0.5 && d > 0) sec = sec - d * std::floor(sec / d);
        if (!fileCameraOf(*model, poseModel(*model, model->animations.empty() ? -1 : 0, sec), sec, file, g, lt, seq, scale, cam, error)) return false;
    } else if (mode == 3) {
        // The scene's Camera clip (on the track named, else the highest with one at t); where there is none, one with a
        // 35° lens in front of the frame, as a Camera clip that is left as it is.
        const int named = int(std::lround(P("camera_track", 0))) - 1;
        const Clip* cc = sceneCameraClip(seq, t, named);
        if (!cc && named >= 0) cc = sceneCameraClip(seq, t, -1);
        if (cc) sceneCamera(p, seq, *cc, t, scale, cam);
        else frontCamera(seq, 35, scale, cam);
    } else {
        frontCamera(seq, P("fov", 35), scale, cam);
    }
    return true;
}

// Tangents (along the uvs' u, across the normal) at the corners that have none, for a normal map the model's own
// materials do not have: each corner's from the triangles round it.
void fillTangents(PosedTriangles& t) {
    const size_t n = t.positions.size() / 3;
    if (t.uvs.size() != n * 2 || t.normals.size() != n * 3) return;
    t.tangents.resize(n * 4, 0.0f);
    std::vector<double> sum(n * 3, 0), across(n * 3, 0);
    for (size_t i = 0; i + 2 < t.indices.size(); i += 3) {
        const uint32_t v[3] = {t.indices[i], t.indices[i + 1], t.indices[i + 2]};
        const float* P[3] = {&t.positions[v[0] * 3], &t.positions[v[1] * 3], &t.positions[v[2] * 3]};
        const float* U[3] = {&t.uvs[v[0] * 2], &t.uvs[v[1] * 2], &t.uvs[v[2] * 2]};
        const double du1 = U[1][0] - U[0][0], dv1 = U[1][1] - U[0][1], du2 = U[2][0] - U[0][0], dv2 = U[2][1] - U[0][1];
        const double det = du1 * dv2 - du2 * dv1;
        if (std::fabs(det) < 1e-20) continue;
        for (int k = 0; k < 3; ++k) {
            const double e1 = P[1][k] - P[0][k], e2 = P[2][k] - P[0][k];
            for (uint32_t c : v) sum[c * 3 + size_t(k)] += (e1 * dv2 - e2 * dv1) / det, across[c * 3 + size_t(k)] += (e2 * du1 - e1 * du2) / det;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        float* T = &t.tangents[i * 4];
        if (T[0] * T[0] + T[1] * T[1] + T[2] * T[2] > 1e-12f) continue;  // (the model's own)
        const float* N = &t.normals[i * 3];
        double g[3] = {sum[i * 3], sum[i * 3 + 1], sum[i * 3 + 2]};
        const double d = g[0] * N[0] + g[1] * N[1] + g[2] * N[2];
        for (int k = 0; k < 3; ++k) g[k] -= N[k] * d;
        const double l = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (l < 1e-12) continue;
        const double c[3] = {N[1] * g[2] - N[2] * g[1], N[2] * g[0] - N[0] * g[2], N[0] * g[1] - N[1] * g[0]};
        const double s = c[0] * across[i * 3] + c[1] * across[i * 3 + 1] + c[2] * across[i * 3 + 2];
        for (int k = 0; k < 3; ++k) T[k] = float(g[k] / l);
        T[3] = s < 0 ? -1.0f : 1.0f;
    }
}

}  // namespace

std::shared_ptr<const Model> shapeModel(int shape, double aspect, const std::array<float, 4>& color, float metal, float rough) {
    auto model = std::make_shared<Model>();
    Model& m = *model;
    m.path = "shape";
    ModelMaterial mat;
    mat.name = "Shape";
    mat.baseColor = color;
    mat.metallic = metal, mat.roughness = rough;
    mat.doubleSided = shape == 1;
    m.materials.push_back(mat);
    ModelPrimitive pr;
    pr.material = 0;
    using V = std::array<double, 3>;
    auto vertex = [&](const V& q, const V& n, double u, double v) {
        for (int k = 0; k < 3; ++k) pr.positions.push_back(float(q[size_t(k)])), pr.normals.push_back(float(n[size_t(k)]));
        pr.uvs.push_back(float(u)), pr.uvs.push_back(float(v));
        return uint32_t(pr.positions.size() / 3 - 1);
    };
    // A face of corners a b c d (top left, top right, bottom left, bottom right as seen from outside).
    auto quad = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { pr.indices.insert(pr.indices.end(), {a, c, b, b, c, d}); };
    // A flat rectangle: its middle, outward normal, right and up (half sizes in them).
    auto face = [&](const V& mid, const V& n, const V& r, const V& up) {
        uint32_t i[4];
        for (int k = 0; k < 4; ++k) {
            const double sx = k & 1 ? 1 : -1, sy = k & 2 ? -1 : 1;
            i[k] = vertex({mid[0] + r[0] * sx + up[0] * sy, mid[1] + r[1] * sx + up[1] * sy, mid[2] + r[2] * sx + up[2] * sy}, n, k & 1 ? 1 : 0,
                          k & 2 ? 1 : 0);
        }
        quad(i[0], i[1], i[2], i[3]);
    };
    constexpr double pi = 3.14159265358979323846;
    if (shape == 1) {
        face({0, 0, 0}, {0, 0, 1}, {std::max(1e-6, aspect) / 2, 0, 0}, {0, 0.5, 0});
    } else if (shape == 2) {
        face({0, 0, 0.5}, {0, 0, 1}, {0.5, 0, 0}, {0, 0.5, 0});
        face({0, 0, -0.5}, {0, 0, -1}, {-0.5, 0, 0}, {0, 0.5, 0});
        face({0.5, 0, 0}, {1, 0, 0}, {0, 0, -0.5}, {0, 0.5, 0});
        face({-0.5, 0, 0}, {-1, 0, 0}, {0, 0, 0.5}, {0, 0.5, 0});
        face({0, 0.5, 0}, {0, 1, 0}, {0.5, 0, 0}, {0, 0, -0.5});
        face({0, -0.5, 0}, {0, -1, 0}, {0.5, 0, 0}, {0, 0, 0.5});
    } else if (shape == 3 || shape == 4) {
        // Round the side from the back (u 0) through the front (u 0.5, facing +z) to the back again.
        const int around = 64, down = shape == 3 ? 32 : 1;
        const uint32_t first = uint32_t(pr.positions.size() / 3);
        for (int i = 0; i <= down; ++i)
            for (int j = 0; j <= around; ++j) {
                const double u = double(j) / around, v = double(i) / down, phi = 2 * pi * (u - 0.5);
                if (shape == 3) {
                    const double th = pi * v;
                    const V n{std::sin(th) * std::sin(phi), std::cos(th), std::sin(th) * std::cos(phi)};
                    vertex({n[0] / 2, n[1] / 2, n[2] / 2}, n, u, v);
                } else {
                    const V n{std::sin(phi), 0, std::cos(phi)};
                    vertex({n[0] / 2, 0.5 - v, n[2] / 2}, n, u, v);
                }
            }
        for (int i = 0; i < down; ++i)
            for (int j = 0; j < around; ++j) {
                const uint32_t a = first + uint32_t(i * (around + 1) + j);
                quad(a, a + 1, a + uint32_t(around + 1), a + uint32_t(around + 2));
            }
        if (shape == 4)  // its ends, the picture laid across them
            for (const double y : {0.5, -0.5}) {
                const uint32_t mid = vertex({0, y, 0}, {0, y * 2, 0}, 0.5, 0.5);
                const uint32_t ring = uint32_t(pr.positions.size() / 3);
                for (int j = 0; j <= around; ++j) {
                    const double phi = 2 * pi * j / around;
                    vertex({std::sin(phi) / 2, y, std::cos(phi) / 2}, {0, y * 2, 0}, 0.5 + std::sin(phi) / 2, 0.5 + std::cos(phi) / 2 * (y > 0 ? 1 : -1));
                }
                for (int j = 0; j < around; ++j) pr.indices.insert(pr.indices.end(), {mid, ring + uint32_t(j), ring + uint32_t(j + 1)});
            }
    }
    // Every triangle wound to face out (anticlockwise seen from the side its normals face), its slivers at the poles left out.
    std::vector<uint32_t> kept;
    for (size_t t = 0; t + 2 < pr.indices.size(); t += 3) {
        uint32_t i[3] = {pr.indices[t], pr.indices[t + 1], pr.indices[t + 2]};
        auto P = [&](uint32_t v) { return V{pr.positions[v * 3], pr.positions[v * 3 + 1], pr.positions[v * 3 + 2]}; };
        const V a = P(i[0]), b = P(i[1]), c = P(i[2]);
        const V e1{b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const V n{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        double out = 0;
        for (const uint32_t v : i) out += n[0] * pr.normals[v * 3] + n[1] * pr.normals[v * 3 + 1] + n[2] * pr.normals[v * 3 + 2];
        if (n[0] * n[0] + n[1] * n[1] + n[2] * n[2] < 1e-18) continue;
        if (out < 0) std::swap(i[1], i[2]);
        kept.insert(kept.end(), i, i + 3);
    }
    pr.indices = std::move(kept);
    ModelMesh mesh;
    mesh.name = "Shape";
    mesh.primitives.push_back(std::move(pr));
    m.meshes.push_back(std::move(mesh));
    ModelNode node;
    node.name = "Shape";
    node.mesh = 0;
    m.nodes.push_back(node);
    m.roots.push_back(0);
    return model;
}

std::shared_ptr<const ModelTexture> pictureTexture(const Image& layer, const Sequence& seq, int largest) {
    if (layer.empty()) return nullptr;
    largest = std::max(1, largest);
    const SceneGrading* sg = currentSceneGrading();
    const ColorSpace& from = sg ? *sg->linear : sequenceColorSpace(seq);
    double mtx[9];
    primariesMatrix(from.primaries, Primaries::Bt709, mtx);
    const int step = std::max(1, (std::max(layer.width, layer.height) + largest - 1) / largest);
    const int w = (layer.width + step - 1) / step, h = (layer.height + step - 1) / step;
    std::vector<float> rgba(size_t(w) * size_t(h) * 4);
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                double sum[4] = {0, 0, 0, 0};
                int n = 0;
                for (int sy = y * step; sy < std::min(layer.height, (y + 1) * step); ++sy)
                    for (int sx = x * step; sx < std::min(layer.width, (x + 1) * step); ++sx, ++n) {
                        const float* q = layer.at(sx, sy);
                        const float a = std::clamp(q[3], 0.0f, 1.0f);
                        if (!(a > 1e-6f)) continue;
                        double l[3];
                        for (int k = 0; k < 3; ++k) l[k] = toLinear(from.transfer, q[k] / a);
                        for (int k = 0; k < 3; ++k) sum[k] += std::max(0.0, mtx[k * 3] * l[0] + mtx[k * 3 + 1] * l[1] + mtx[k * 3 + 2] * l[2]) * a;
                        sum[3] += a;
                    }
                float* o = rgba.data() + (size_t(y) * size_t(w) + size_t(x)) * 4;
                for (int k = 0; k < 4; ++k) o[k] = float(sum[k] / std::max(1, n));
            }
    });
    auto t = std::make_shared<ModelTexture>(linearModelTexture(w, h, std::move(rgba)));
    t->wrapS = t->wrapT = ModelTexture::Wrap::Clamp;
    return t;
}

ModelLight settingsLight(const Effect& g, FrameTime lt, const std::array<double, 3>& mid, double size, float* ambient) {
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    const double az = P("light_angle", -40) * kDeg, el = P("light_height", 45) * kDeg;
    const std::array<double, 3> towards{std::cos(el) * std::sin(az), std::sin(el), std::cos(el) * std::cos(az)};
    ModelLight light;
    const int kind = int(std::lround(P("light_kind", 0)));
    light.kind = kind == 1 ? ModelLight::Kind::Point : kind == 2 ? ModelLight::Kind::Spot : ModelLight::Kind::Directional;
    light.direction = {-towards[0], -towards[1], -towards[2]};
    const double distance = P("light_distance", 3) * size;
    light.position = {mid[0] + towards[0] * distance, mid[1] + towards[1] * distance, mid[2] + towards[2] * distance};
    light.color = {float(P("light_color.r", 1)), float(P("light_color.g", 1)), float(P("light_color.b", 1))};
    light.intensity = 3.14159265358979323846 * P("light_strength", 100) / 100 * (light.kind == ModelLight::Kind::Directional ? 1 : distance * distance);
    light.outerCone = std::clamp(P("spot_angle", 30), 1.0, 85.0) * kDeg;
    light.innerCone = light.outerCone * 0.8;
    light.shadows = P("shadows", 1) > 0.5;
    if (ambient) *ambient = float(P("ambient", 30) / 100);
    return light;
}


int modelCameraTrack(const Sequence& seq, size_t track, const Clip& c, FrameTime t) { return cameraTrackOf(seq, track, c.generator, t - c.start, t); }

const Clip* sceneCameraClip(const Sequence& seq, FrameTime t, int track) {
    auto camera = [&](size_t k) -> const Clip* {
        if (k >= seq.videoTracks.size() || seq.videoTracks[k].muted) return nullptr;
        const Clip* c = clipOn(seq.videoTracks[k], t);
        return c && c->enabled && c->isGenerator() && c->generator.type == "camera3d" ? c : nullptr;
    };
    if (track >= 0) return camera(size_t(track));
    for (size_t k = seq.videoTracks.size(); k-- > 0;)
        if (const Clip* c = camera(k)) return c;
    return nullptr;
}

void sceneCamera(const Project& p, const Sequence& seq, const Clip& camera, FrameTime t, double scale, ModelCamera& cam) {
    ExpressionScope expressions(&p, &seq, &camera);  // (its own expressions see its own clip)
    const Effect& g = camera.generator;
    const FrameTime lt = t - camera.start;
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    // (a focal length, on a 36 mm wide sensor, in place of the field of view when it is given)
    const double focal = P("focal_length", 0);
    frontCamera(seq, focal > 0 ? 2 * std::atan(18 / focal) / kDeg : P("fov", 35), scale, cam);
    // Moved from where the frame fills its view, and turned (or aimed at a point, then rolled).
    const std::array<double, 3> at{P("pos_x", 0), P("pos_y", 0), cam.C[2] + P("pos_z", 0)};
    std::array<double, 3> right, up, back;
    if (P("aim", 0) > 0.5) {
        std::array<double, 3> b{at[0] - P("aim_x", 0), at[1] - P("aim_y", 0), at[2] - P("aim_z", 0)};
        double l = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
        if (l < 1e-9) b = {0, 0, 1}, l = 1;
        for (double& v : b) v /= l;
        // Right is level (across y), unless it looks straight up or down.
        std::array<double, 3> r{b[2], 0, -b[0]};
        double rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
        if (rl < 1e-9) r = {1, 0, 0}, rl = 1;
        for (double& v : r) v /= rl;
        const std::array<double, 3> u{b[1] * r[2] - b[2] * r[1], b[2] * r[0] - b[0] * r[2], b[0] * r[1] - b[1] * r[0]};
        const double roll = P("rot_z", 0) * kDeg, cr = std::cos(roll), sr = std::sin(roll);
        for (int k = 0; k < 3; ++k) right[size_t(k)] = r[size_t(k)] * cr + u[size_t(k)] * sr, up[size_t(k)] = u[size_t(k)] * cr - r[size_t(k)] * sr;
        back = b;
    } else {
        const Mat4 m = turned(P("rot_x", 0), P("rot_y", 0), P("rot_z", 0));
        right = transformDirection(m, {1, 0, 0}), up = transformDirection(m, {0, 1, 0}), back = transformDirection(m, {0, 0, 1});
    }
    cam.R = {right[0], right[1], right[2], -up[0], -up[1], -up[2], -back[0], -back[1], -back[2]};
    cam.C = at;
}

std::string shadowWorldOf(const Sequence& seq, const Clip& c, const Effect& g, FrameTime t) {
    const bool model = &g == &c.generator;
    const FrameTime lt = t - c.start;
    const long mode = std::lround(g.p("camera", lt, model ? 0 : 3));
    if (mode == 1) {
        const int ti = trackOf(seq, c);
        return "solve:" + std::to_string(ti >= 0 ? cameraTrackOf(seq, size_t(ti), g, lt, t) : -1);
    }
    if (mode == 2) return "file:" + (g.s("camera_file").empty() && model ? g.s("file") : g.s("camera_file"));
    return "front";  // (its own camera and the scene's: the frame at z = 0, a unit a pixel)
}

bool effectCamera(const Project& p, const Sequence& seq, const Clip& c, const Effect& g, FrameTime t, double scale, ModelCamera& cam,
                  std::string* error) {
    double groundY = 0;
    bool onGround = false;
    const long mode = std::lround(g.p("camera", t - c.start, 3));
    return clipCamera(p, seq, c, g, t, scale, trackOf(seq, c), mode, cam, groundY, onGround, error);
}

int modelLightTrack(const Sequence& seq, size_t track, const Clip& c, FrameTime t) {
    const int v = int(std::lround(c.generator.p("env_track", t - c.start, 0)));
    return v > 0 && v - 1 < int(seq.videoTracks.size()) && v - 1 != int(track) ? v - 1 : -1;
}

int modelTextureTrack(const Sequence& seq, size_t track, const Clip& c, FrameTime t) {
    const int v = int(std::lround(c.generator.p("texture_track", t - c.start, 0)));
    return v > 0 && v - 1 < int(seq.videoTracks.size()) && v - 1 != int(track) ? v - 1 : -1;
}

int modelProjectionTrack(const Sequence& seq, size_t track, const Clip& c, FrameTime t) {
    const int v = int(std::lround(c.generator.p("proj_track", t - c.start, 0)));
    return v > 0 && v - 1 < int(seq.videoTracks.size()) && v - 1 != int(track) ? v - 1 : -1;
}

FrameTime modelProjectionFrame(const Clip& c, FrameTime t) {
    const FrameTime lt = t - c.start;
    return c.generator.p("proj_hold", lt, 0) > 0.5 ? FrameTime(std::llround(c.generator.p("proj_frame", lt, 0))) : t;
}

bool modelClipScene(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, int w, int h, double scale,
                    const std::function<Image(int track)>& trackLayer, ModelScene& scene, ModelCamera& cam,
                    std::shared_ptr<const Model>& model, std::string* error,
                    const std::function<Image(int track, FrameTime at)>& trackLayerAt) {
    const Effect& g = c.generator;
    const FrameTime lt = t - c.start;
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    const int shape = int(std::lround(P("shape", 0)));
    const std::string file = shape > 0 ? std::string("shape") : g.s("file");
    if (shape > 0) {
        auto lin = [](double v) { return float(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4)); };
        model = shapeModel(shape, double(seq.width) / std::max(1, seq.height),
                           {lin(P("shape_color.r", 0.8)), lin(P("shape_color.g", 0.8)), lin(P("shape_color.b", 0.8)), 1},
                           float(P("shape_metal", 0) / 100), float(P("shape_rough", 50) / 100));
    } else {
        if (file.empty()) {
            if (error) *error = "Choose a model file (glTF, GLB, OBJ or USD)";
            return false;
        }
        if (isSplatFile(file)) {
            if (error) *error = file + " is Gaussian splats, not a model";
            return false;
        }
        model = cachedModel(file, error);
        if (!model) return false;
    }
    const int ti = trackOf(seq, c);
    const double fps = seq.fpsValue();

    // Its pose: the animation chosen (1-based; 0 none) at the clip's time, its speed and offset, looped.
    const int animation = int(std::lround(P("animation", 1))) - 1;
    double sec = lt / fps * P("anim_speed", 100) / 100 + P("anim_offset", 0);
    if (animation >= 0 && size_t(animation) < model->animations.size()) {
        const double d = model->animations[size_t(animation)].duration;
        if (P("loop", 1) > 0.5 && d > 0) sec = sec - d * std::floor(sec / d);
    }
    const PosedTriangles rest = posedTriangles(*model, poseModel(*model, -1, 0));
    std::array<double, 3> lo, hi;
    if (!modelBounds(rest, lo, hi)) {
        if (error) *error = file + " has nothing to draw";
        return false;
    }
    const ModelPose pose = poseModel(*model, animation, sec);
    PosedTriangles posed = posedTriangles(*model, pose);

    // Into the world: centred on its rest bounds (standing on their bottom when asked), sized, turned and moved; seen
    // through a file's camera, left where the file has it.
    const long mode = std::lround(P("camera", 0));
    const bool fileCamera = mode == 2 && shape == 0;
    const double k = clipScale(g, lt, mode, lo, hi);
    const Mat4 place = clipPlace(g, lt, mode, k, lo, hi);
    const Mat4 normalM = inverse4(place);
    for (size_t i = 0; i < posed.positions.size() / 3; ++i) {
        const std::array<double, 3> q = transformPoint(place, {posed.positions[i * 3], posed.positions[i * 3 + 1], posed.positions[i * 3 + 2]});
        const double n0 = posed.normals[i * 3], n1 = posed.normals[i * 3 + 1], n2 = posed.normals[i * 3 + 2];
        double n[3] = {normalM[0] * n0 + normalM[1] * n1 + normalM[2] * n2, normalM[4] * n0 + normalM[5] * n1 + normalM[6] * n2,
                       normalM[8] * n0 + normalM[9] * n1 + normalM[10] * n2};
        const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        const std::array<double, 3> tg = transformDirection(place, {posed.tangents[i * 4], posed.tangents[i * 4 + 1], posed.tangents[i * 4 + 2]});
        for (int a = 0; a < 3; ++a) {
            posed.positions[i * 3 + size_t(a)] = float(q[size_t(a)]);
            posed.normals[i * 3 + size_t(a)] = float(l > 0 ? n[a] / l : 0);
            posed.tangents[i * 4 + size_t(a)] = float(tg[size_t(a)]);
        }
    }
    // The ground under the model's rest pose as placed.
    double groundY = 1e300, size = 0;
    std::array<double, 3> wlo{1e300, 1e300, 1e300}, whi{-1e300, -1e300, -1e300};
    for (int corner = 0; corner < 8; ++corner) {
        const std::array<double, 3> q = transformPoint(place, {corner & 1 ? hi[0] : lo[0], corner & 2 ? hi[1] : lo[1], corner & 4 ? hi[2] : lo[2]});
        groundY = std::min(groundY, q[1]);
        for (int a = 0; a < 3; ++a) wlo[size_t(a)] = std::min(wlo[size_t(a)], q[size_t(a)]), whi[size_t(a)] = std::max(whi[size_t(a)], q[size_t(a)]);
    }
    size = std::max({whi[0] - wlo[0], whi[1] - wlo[1], whi[2] - wlo[2]});
    const std::array<double, 3> mid{(wlo[0] + whi[0]) / 2, (wlo[1] + whi[1]) / 2, (wlo[2] + whi[2]) / 2};

    // The camera: the file's own, unless another file is named for it.
    bool onGround = true;
    if (fileCamera && g.s("camera_file").empty()) {
        if (!fileCameraOf(*model, pose, sec, file, g, lt, seq, scale, cam, error)) return false;
    } else if (!clipCamera(p, seq, c, g, t, scale, ti, mode, cam, groundY, onGround, error)) {
        return false;
    }
    (void)w, (void)h;

    // Its light.
    scene = ModelScene{};
    scene.triangles = std::move(posed);
    scene.model = model.get();
    const int kind = int(std::lround(P("light_kind", 0)));
    float ambient = 0;
    const ModelLight light = settingsLight(g, lt, mid, size, &ambient);
    scene.ambient = {ambient, ambient, ambient};
    if (kind == 3) addFileLights(model, pose, place, k, scene);
    else if (P("light_strength", 100) > 0) scene.lights.push_back(light);
    if (const int lt2 = ti >= 0 ? modelLightTrack(seq, size_t(ti), c, t) : -1; lt2 >= 0 && trackLayer) {
        scene.environment = environmentFrom(trackLayer(lt2), seq);
        scene.environmentRotation = P("env_rotation", 0) * kDeg;
        scene.environmentIntensity = float(P("env_strength", 100) / 100);
    } else if (scene.environment) {  // (the file's dome light)
        scene.environmentRotation += P("env_rotation", 0) * kDeg;
        scene.environmentIntensity = float(P("env_strength", 100) / 100);
    }
    if (const int tt = ti >= 0 ? modelTextureTrack(seq, size_t(ti), c, t) : -1; tt >= 0 && trackLayer) {
        scene.picture = pictureTexture(trackLayer(tt), seq);
        scene.pictureMaterial = int(std::lround(P("texture_material", 0))) - 1;
        scene.pictureAsIs = std::lround(P("texture_light", 0)) == 1;
    }
    // A picture projected onto it through a camera chosen as the model's is (the "proj_" settings), at t or held at
    // one frame (with the camera as it was then).
    if (const int pt = ti >= 0 ? modelProjectionTrack(seq, size_t(ti), c, t) : -1; pt >= 0 && (trackLayer || trackLayerAt)) {
        const FrameTime at = modelProjectionFrame(c, t);
        Effect pe;
        pe.type = g.type;
        for (const auto& [key, value] : g.params)
            if (key.rfind("proj_", 0) == 0) pe.params[key.substr(5)] = value;
        for (const auto& [key, value] : g.strings)
            if (key.rfind("proj_", 0) == 0) pe.strings[key.substr(5)] = value;
        const long pmode = std::lround(P("proj_camera", 1));
        auto pr = std::make_shared<ModelProjection>();
        double pg = 0;
        bool po = false;
        // (without its camera now, the model is drawn without the projection, and says why)
        std::string why;
        if (!clipCamera(p, seq, c, pe, at, scale, ti, pmode, pr->camera, pg, po, &why)) {
            if (error) *error = "The projection: " + why;
        } else {
            const Image pic = at != t && trackLayerAt ? trackLayerAt(pt, at) : trackLayer ? trackLayer(pt) : trackLayerAt(pt, t);
            pr->picture = pictureTexture(pic, seq);
            pr->width = seq.width * scale, pr->height = seq.height * scale;
            pr->material = int(std::lround(P("proj_material", 0))) - 1;
            pr->mix = float(std::clamp(P("proj_mix", 100) / 100, 0.0, 1.0));
            pr->lit = std::lround(P("proj_light", 0)) == 1;
            if (pr->picture) scene.projection = pr;
        }
    }
    scene.ground = onGround && P("ground", 1) > 0.5;
    scene.groundHeight = groundY;
    scene.groundStrength = float(P("ground_strength", 80) / 100);
    scene.opacity = float(P("opacity", 100) / 100);
    return true;
}

namespace {

// The eigenvalues and eigenvectors (the columns of V, row-major) of symmetric A (row-major), by Jacobi's rotations.
void symmetricEigen(std::array<double, 9> A, std::array<double, 3>& values, std::array<double, 9>& V) {
    V = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (int sweep = 0; sweep < 64; ++sweep) {
        const double off = A[1] * A[1] + A[2] * A[2] + A[5] * A[5];
        if (off < 1e-30 * (A[0] * A[0] + A[4] * A[4] + A[8] * A[8]) || off == 0) break;
        for (const auto& [pi, qi] : {std::pair{0, 1}, std::pair{0, 2}, std::pair{1, 2}}) {
            const size_t p = size_t(pi), q = size_t(qi);
            const double apq = A[p * 3 + q];
            if (apq == 0) continue;
            const double theta = (A[q * 3 + q] - A[p * 3 + p]) / (2 * apq);
            const double t = (theta >= 0 ? 1 : -1) / (std::fabs(theta) + std::sqrt(theta * theta + 1));
            const double c = 1 / std::sqrt(t * t + 1), s = t * c;
            for (size_t k = 0; k < 3; ++k) {  // A = Jᵀ A J, columns then rows
                const double akp = A[k * 3 + p], akq = A[k * 3 + q];
                A[k * 3 + p] = c * akp - s * akq, A[k * 3 + q] = s * akp + c * akq;
            }
            for (size_t k = 0; k < 3; ++k) {
                const double apk = A[p * 3 + k], aqk = A[q * 3 + k];
                A[p * 3 + k] = c * apk - s * aqk, A[q * 3 + k] = s * apk + c * aqk;
            }
            for (size_t k = 0; k < 3; ++k) {
                const double vkp = V[k * 3 + p], vkq = V[k * 3 + q];
                V[k * 3 + p] = c * vkp - s * vkq, V[k * 3 + q] = s * vkp + c * vkq;
            }
        }
    }
    values = {A[0], A[4], A[8]};
}

// A rotation matrix (row-major, determinant 1) as a unit quaternion x, y, z, w.
std::array<double, 4> quaternionOf(const std::array<double, 9>& m) {
    std::array<double, 4> q;
    const double tr = m[0] + m[4] + m[8];
    if (tr > 0) {
        const double s = std::sqrt(tr + 1) * 2;
        q = {(m[7] - m[5]) / s, (m[2] - m[6]) / s, (m[3] - m[1]) / s, s / 4};
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const double s = std::sqrt(1 + m[0] - m[4] - m[8]) * 2;
        q = {s / 4, (m[1] + m[3]) / s, (m[2] + m[6]) / s, (m[7] - m[5]) / s};
    } else if (m[4] > m[8]) {
        const double s = std::sqrt(1 + m[4] - m[0] - m[8]) * 2;
        q = {(m[1] + m[3]) / s, s / 4, (m[5] + m[7]) / s, (m[2] - m[6]) / s};
    } else {
        const double s = std::sqrt(1 + m[8] - m[0] - m[4]) * 2;
        q = {(m[2] + m[6]) / s, (m[5] + m[7]) / s, s / 4, (m[3] - m[1]) / s};
    }
    const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (double& v : q) v /= l;
    return q;
}

double det3(const std::array<double, 9>& m) {
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

}  // namespace

bool sceneSplats(const Project& p, const Sequence& seq, FrameTime t, Id clip, SplatCloud& out, std::string* error) {
    out = SplatCloud{};
    bool first = true;
    for (const Track& track : seq.videoTracks) {
        if (track.muted && !clip) continue;
        for (const Clip& c : track.clips) {
            if (!c.enabled || t < c.start || t >= c.end() || (clip && c.id != clip) || !c.isGenerator() || c.generator.type != "model3d" ||
                std::lround(c.generator.p("shape", t - c.start, 0)) != 0 || !isSplatFile(c.generator.s("file")))
                continue;
            std::shared_ptr<const SplatCloud> cloud;
            Mat4 place;
            ModelCamera cam;
            SplatRenderOptions so;
            std::string why;
            if (!splatClipScene(p, seq, c, t, 1, cloud, place, cam, so, &why, false, false)) {
                if (error) *error = why;
                continue;
            }
            // What it draws: its cleaning's splats, inside its crop box.
            std::vector<uint8_t> keep = so.keep && so.keep->size() == cloud->count ? *so.keep : std::vector<uint8_t>(cloud->count, 1);
            if (so.crop)
                for (size_t i = 0; i < cloud->count; ++i) {
                    const float* q = &cloud->positions[i * 3];
                    if (q[0] < so.cropLo[0] || q[0] > so.cropHi[0] || q[1] < so.cropLo[1] || q[1] > so.cropHi[1] || q[2] < so.cropLo[2] || q[2] > so.cropHi[2])
                        keep[i] = 0;
                }
            SplatCloud kept = keptSplats(*cloud, keep);
            // (the clip's opacity fades the splats' picture as a whole, which no splat's own opacity can hold)
            if (so.opacity < 1)
                out.notes.push_back((c.name.empty() ? std::string("A clip") : c.name) + " is drawn at " + std::to_string(int(std::lround(so.opacity * 100))) +
                                    "% opacity, which fades its picture as a whole: its splats are written at their own opacities");
            // The placing's matrix, and its turn alone (M (Mᵀ M)^-1/2) for the harmonics.
            const std::array<double, 9> M{place[0], place[4], place[8], place[1], place[5], place[9], place[2], place[6], place[10]};
            std::array<double, 9> MtM{};
            for (size_t i = 0; i < 3; ++i)
                for (size_t j = 0; j < 3; ++j) MtM[i * 3 + j] = M[i] * M[j] + M[3 + i] * M[3 + j] + M[6 + i] * M[6 + j];
            std::array<double, 3> ev;
            std::array<double, 9> V;
            symmetricEigen(MtM, ev, V);
            std::array<double, 9> inv{}, turn{};
            for (size_t i = 0; i < 3; ++i)
                for (size_t j = 0; j < 3; ++j)
                    for (size_t k = 0; k < 3; ++k) inv[i * 3 + j] += V[i * 3 + k] * V[j * 3 + k] / std::sqrt(std::max(ev[k], 1e-300));
            for (size_t i = 0; i < 3; ++i)
                for (size_t j = 0; j < 3; ++j) turn[i * 3 + j] = M[i * 3] * inv[j] + M[i * 3 + 1] * inv[3 + j] + M[i * 3 + 2] * inv[6 + j];
            if (kept.shDegree > 0) rotateSplatHarmonics(kept, turn);
            if (first) {
                out.shDegree = kept.shDegree, out.linearColor = kept.linearColor, out.antialiased = kept.antialiased;
                first = false;
            } else if (kept.antialiased != out.antialiased) {
                out.notes.push_back("Splats trained with and without the screen-space filter are written together");
            }
            if (kept.shDegree > out.shDegree) {
                // (the harmonics so far taken to the higher degree, the added coefficients 0)
                const size_t from = size_t(out.shCoefficients()) * 3, to = size_t((kept.shDegree + 1) * (kept.shDegree + 1) - 1) * 3;
                std::vector<float> sh(out.count * to, 0.0f);
                for (size_t i = 0; i < out.count; ++i) std::copy_n(out.sh.begin() + std::ptrdiff_t(i * from), from, sh.begin() + std::ptrdiff_t(i * to));
                out.sh = std::move(sh);
                out.shDegree = kept.shDegree;
            }
            const size_t K = size_t(out.shCoefficients()) * 3, Kk = size_t(kept.shCoefficients()) * 3;
            for (size_t i = 0; i < kept.count; ++i) {
                const float* pp = &kept.positions[i * 3];
                const std::array<double, 3> w = transformPoint(place, {pp[0], pp[1], pp[2]});
                out.positions.insert(out.positions.end(), {float(w[0]), float(w[1]), float(w[2])});
                // Σ = (M R S) (M R S)ᵀ, taken apart again as R' S'² R'ᵀ.
                const float* rq = &kept.rotations[i * 4];
                const double x = rq[0], y = rq[1], z = rq[2], q = rq[3];
                const std::array<double, 9> R{1 - 2 * (y * y + z * z), 2 * (x * y - q * z),     2 * (x * z + q * y),
                                              2 * (x * y + q * z),     1 - 2 * (x * x + z * z), 2 * (y * z - q * x),
                                              2 * (x * z - q * y),     2 * (y * z + q * x),     1 - 2 * (x * x + y * y)};
                std::array<double, 9> A{};
                for (size_t r = 0; r < 3; ++r)
                    for (size_t k = 0; k < 3; ++k)
                        A[r * 3 + k] = (M[r * 3] * R[k] + M[r * 3 + 1] * R[3 + k] + M[r * 3 + 2] * R[6 + k]) * kept.scales[i * 3 + k];
                std::array<double, 9> S{};
                for (size_t r = 0; r < 3; ++r)
                    for (size_t k = 0; k < 3; ++k) S[r * 3 + k] = A[r * 3] * A[k * 3] + A[r * 3 + 1] * A[k * 3 + 1] + A[r * 3 + 2] * A[k * 3 + 2];
                std::array<double, 3> s2;
                std::array<double, 9> axes;
                symmetricEigen(S, s2, axes);
                if (det3(axes) < 0)
                    for (size_t r = 0; r < 3; ++r) axes[r * 3 + 2] = -axes[r * 3 + 2];
                const std::array<double, 4> rot = quaternionOf(axes);
                out.scales.insert(out.scales.end(), {float(std::sqrt(std::max(0.0, s2[0]))), float(std::sqrt(std::max(0.0, s2[1]))), float(std::sqrt(std::max(0.0, s2[2])))});
                out.rotations.insert(out.rotations.end(), {float(rot[0]), float(rot[1]), float(rot[2]), float(rot[3])});
                out.opacities.push_back(kept.opacities[i]);
                // (its colour in the cloud's values: a linear one's made display values, or the other way, as it is drawn)
                for (size_t ch = 0; ch < 3; ++ch) {
                    double v = 0.5 + kSplatSh0 * kept.colors[i * 3 + ch];
                    if (kept.linearColor != out.linearColor)
                        v = out.linearColor ? (v <= 0.04045 ? v / 12.92 : std::pow((std::max(0.0, v) + 0.055) / 1.055, 2.4))
                                            : (v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(std::max(0.0, v), 1 / 2.4) - 0.055);
                    out.colors.push_back(float((v - 0.5) / kSplatSh0));
                }
                const size_t at = out.sh.size();
                out.sh.resize(at + K, 0.0f);
                std::copy_n(kept.sh.begin() + std::ptrdiff_t(i * Kk), Kk, out.sh.begin() + std::ptrdiff_t(at));
                ++out.count;
            }
        }
    }
    if (out.count == 0) {
        if (error && error->empty()) *error = "No splats show there";
        return false;
    }
    out = keptSplats(out, {});  // (its bounds)
    return true;
}

SplatFilter splatClipFilter(const Clip& c, FrameTime lt) {
    const Effect& g = c.generator;
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    SplatFilter f;
    if (P("crop", 0) > 0.5) {
        f.box = P("clean_box", 0) > 0.5 ? 2 : 1;
        const char* names[3][2] = {{"crop_x0", "crop_x1"}, {"crop_y0", "crop_y1"}, {"crop_z0", "crop_z1"}};
        for (int a = 0; a < 3; ++a) {
            const double u = P(names[a][0], -10), v = P(names[a][1], 10);
            f.boxLo[size_t(a)] = float(std::min(u, v)), f.boxHi[size_t(a)] = float(std::max(u, v));
        }
    }
    f.minOpacity = float(std::clamp(P("clean_opacity", 0) / 100, 0.0, 1.0));
    f.maxSize = float(std::max(0.0, P("clean_size", 0)));
    f.neighbourDistance = float(std::max(0.0, P("clean_near", 0)));
    f.neighbours = int(std::clamp<long>(std::lround(P("clean_near_count", 3)), 1, 64));
    f.sphere = int(std::clamp<long>(std::lround(P("clean_sphere", 0)), 0, 2));
    f.sphereCentre = {float(P("clean_sphere_x", 0)), float(P("clean_sphere_y", 0)), float(P("clean_sphere_z", 0))};
    f.sphereRadius = float(std::max(0.0, P("clean_sphere_radius", 1)));
    f.color = int(std::clamp<long>(std::lround(P("clean_color", 0)), 0, 2));
    f.colorValue = {float(P("clean_color_value.r", 0)), float(P("clean_color_value.g", 0)), float(P("clean_color_value.b", 0))};
    f.colorRange = float(std::clamp(P("clean_color_range", 10) / 100, 0.0, 1.0));
    f.removed = g.s("clean_removed");
    return f;
}

bool modelClipPlacement(const Sequence& seq, const Clip& c, FrameTime t, Mat4& place, std::array<double, 3>& lo,
                        std::array<double, 3>& hi, bool& splats, std::string* error) {
    const Effect& g = c.generator;
    const FrameTime lt = t - c.start;
    const int shape = int(std::lround(g.p("shape", lt, 0)));
    const std::string file = g.s("file");
    splats = shape == 0 && !file.empty() && isSplatFile(file);
    if (splats) {
        const std::shared_ptr<const SplatCloud> cloud = cachedSplats(file, error);
        if (!cloud) return false;
        lo = {cloud->lo[0], cloud->lo[1], cloud->lo[2]}, hi = {cloud->hi[0], cloud->hi[1], cloud->hi[2]};
    } else {
        std::shared_ptr<const Model> model;
        if (shape > 0) {
            model = shapeModel(shape, double(seq.width) / std::max(1, seq.height), {1, 1, 1, 1}, 0, 0.5f);
        } else if (file.empty()) {
            if (error) *error = "Choose a model file (glTF, GLB, OBJ or USD)";
            return false;
        } else {
            model = cachedModel(file, error);
        }
        if (!model || !modelBounds(posedTriangles(*model, poseModel(*model, -1, 0)), lo, hi)) {
            if (error && model) *error = file + " has nothing to draw";
            return false;
        }
    }
    const long mode = std::lround(g.p("camera", lt, 0));
    place = clipPlace(g, lt, mode, clipScale(g, lt, mode, lo, hi), lo, hi);
    return true;
}

std::shared_ptr<const CameraSolve> parsedCameraSolve(const Clip& c) { return parsedSolve(c); }

bool splatClipScene(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, double scale,
                    std::shared_ptr<const SplatCloud>& cloud, Mat4& place, ModelCamera& cam, SplatRenderOptions& options,
                    std::string* error, bool draft, bool lit) {
    const Effect& g = c.generator;
    const FrameTime lt = t - c.start;
    auto P = [&](const char* name, double def) { return g.p(name, lt, def); };
    const std::string file = g.s("file");
    if (file.empty()) {
        if (error) *error = "Choose a splat file (PLY or SPZ)";
        return false;
    }
    // The file of a numbered run showing now (at the run's own rate, sped up and offset as an animation is), sized by
    // the file chosen so that it stays put as it plays.
    const double fps = seq.fpsValue();
    const double sec = lt / fps * P("anim_speed", 100) / 100 + P("anim_offset", 0);
    const double rate = P("frames_fps", 0) > 0 ? P("frames_fps", 0) : fps;
    const std::string now = P("frames", 1) > 0.5 ? splatFrameFile(file, sec, rate, P("loop", 1) > 0.5) : file;
    cloud = cachedSplats(now, error);
    if (!cloud) return false;
    std::shared_ptr<const SplatCloud> base = file == now ? cloud : cachedSplats(file);
    if (!base) base = cloud;
    const std::array<double, 3> lo{base->lo[0], base->lo[1], base->lo[2]}, hi{base->hi[0], base->hi[1], base->hi[2]};
    const long mode = std::lround(P("camera", 0));
    const double k = clipScale(g, lt, mode, lo, hi);
    place = clipPlace(g, lt, mode, k, lo, hi);
    double groundY = 0;
    bool onGround = false;
    if (mode == 2 && g.s("camera_file").empty()) {
        if (error) *error = "Splats have no camera of their own: choose a file to take the camera from (USD or glTF)";
        return false;
    }
    const int ti = trackOf(seq, c);
    if (!clipCamera(p, seq, c, c.generator, t, scale, ti, mode, cam, groundY, onGround, error)) return false;
    options = SplatRenderOptions{};
    // What the clip's cleaning keeps (worked out once while the cloud and the settings are the same), thinned for a
    // draft. A crop box alone is tested as the splats are drawn, as it was before there was anything else.
    SplatFilter filter = splatClipFilter(c, lt);
    const long quality = draft ? std::clamp<long>(std::lround(P("draft", 0)), 0, 4) : 0;
    if (quality >= 1 && quality <= 3) filter.share = 1.0 / double(1 << quality);
    options.points = quality == 4;
    SplatFilter rest = filter;
    rest.box = 0;
    if (filter.box == 1 && !rest.any()) {
        options.crop = true;
        for (size_t a = 0; a < 3; ++a) options.cropLo[a] = filter.boxLo[a], options.cropHi[a] = filter.boxHi[a];
    } else {
        options.keep = cachedSplatKeep(cloud, filter);
    }
    options.opacity = float(std::clamp(P("opacity", 100) / 100, 0.0, 1.0));
    // Lit by the scene: its light (a file's lights are a model's: none here) and the ambient light, through the
    // shadows of its scene (its own among them).
    if (lit && P("splat_lit", 0) > 0.5) {
        auto lighting = std::make_shared<SplatLighting>();
        std::array<double, 3> wlo{1e300, 1e300, 1e300}, whi{-1e300, -1e300, -1e300};
        for (int corner = 0; corner < 8; ++corner) {
            const std::array<double, 3> q = transformPoint(place, {corner & 1 ? hi[0] : lo[0], corner & 2 ? hi[1] : lo[1], corner & 4 ? hi[2] : lo[2]});
            for (size_t a = 0; a < 3; ++a) wlo[a] = std::min(wlo[a], q[a]), whi[a] = std::max(whi[a], q[a]);
        }
        const std::array<double, 3> mid{(wlo[0] + whi[0]) / 2, (wlo[1] + whi[1]) / 2, (wlo[2] + whi[2]) / 2};
        float ambient = 0;
        ModelLight light = settingsLight(g, lt, mid, std::max({whi[0] - wlo[0], whi[1] - wlo[1], whi[2] - wlo[2]}), &ambient);
        lighting->ambient = {ambient, ambient, ambient};
        if (std::lround(P("light_kind", 0)) != 3 && P("light_strength", 100) > 0) {
            light.shadows = true;
            lighting->lights.push_back(light);
            const SceneShadows sh = light.kind != ModelLight::Kind::Point ? sceneShadows(p, seq, t, shadowWorldOf(seq, c, g, t), {}, {}, &c) : SceneShadows{};
            lighting->maps.push_back(sh.world ? sh.world->map(light, 2048) : nullptr);
        }
        options.lighting = std::move(lighting);
    }
    return true;
}

namespace {

// A card's picture at t as a PNG (sRGB, straight alpha, 8 bits): its clip's picture on the sequence's frame as its own
// transform leaves it, before its 3D layer (drawn alone, the 3D layers on it turned off). An HDR or wide gamut
// sequence's picture is brought to SDR in Rec.709's primaries first (tone mapped as an SDR delivery is), so the file
// holds what it says; a Rec.709 or sRGB sequence's values go in as they are.
std::string cardPicturePng(const Project& p, const Sequence& seq, size_t track, const Clip& c, FrameTime t) {
    Sequence alone = seq;
    if (track >= alone.videoTracks.size()) return {};
    for (Clip& k : alone.videoTracks[track].clips)
        if (k.id == c.id)
            for (Effect& e : k.effects)
                if (e.type == "layer_3d") e.enabled = false;
    RenderOptions o;
    o.highQuality = true;
    o.soloVideoTrack = int(track);
    Image img = renderSequenceFrame(p, alone, t, o);
    if (img.empty()) return {};
    if (const ColorSpace& space = sequenceColorSpace(alone); space.hdr() || space.primaries != Primaries::Bt709)
        convertColor(img, space, rec709Space(), std::clamp(alone.hdrPeakNits, 100.0, 10000.0));
    QImage q(img.width, img.height, QImage::Format_RGBA8888);
    for (int y = 0; y < img.height; ++y) {
        uchar* row = q.scanLine(y);
        for (int x = 0; x < img.width; ++x) {
            const float* v = img.at(x, y);
            const float a = std::clamp(v[3], 0.0f, 1.0f);
            for (int k = 0; k < 3; ++k) row[x * 4 + k] = uchar(std::lround(std::clamp(a > 0 ? v[k] / a : 0.0f, 0.0f, 1.0f) * 255));
            row[x * 4 + 3] = uchar(std::lround(a * 255));
        }
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!q.save(&buffer, "PNG")) return {};
    return bytes.toStdString();
}

// A 3D Model clip of a USD file as references to the file's own layers (SolvedSceneMesh::usdFile), placed by the clip
// at each of the solve's frames it plays over (the clip's place, after the file's Z-up stage is stood up), its time
// codes the solve's as it plays. False when references cannot show it as it plays (a shape, another kind of file, an
// animated file held still or looping within the clip, played at a speed that changes or backwards): then its mesh.
bool usdReference(const Sequence& seq, const Clip& c, const Clip& footage, const Model& model, SolvedSceneMesh& out) {
    const Effect& g = c.generator;
    const std::string file = g.s("file");
    const std::shared_ptr<const CameraSolve> solve = parsedSolve(footage);
    usd::Stage stage;
    if (std::lround(g.p("shape", 0, 0)) > 0 || !usd::isUsdPath(file) || !solve || !usd::openStage(file, stage)) return false;
    std::array<double, 3> lo, hi;
    if (!modelBounds(posedTriangles(model, poseModel(model, -1, 0)), lo, hi)) return false;
    const Mat4 up = stage.layer.upAxis == "Z" ? trsMatrix({0, 0, 0}, {-std::sqrt(0.5), 0, 0, std::sqrt(0.5)}, {1, 1, 1}) : identity4();
    const bool animated = !model.animations.empty();
    const double fps = seq.fpsValue(), perSecond = stage.layer.timeCodesPerSecondOr24();
    const double start = stage.layer.hasTimeRange ? stage.layer.startTimeCode : 0;
    std::vector<std::pair<double, double>> times;  // (the solve's time code, the file's)
    const FrameTime from = std::max(c.start, footage.start), to = std::min(c.end(), footage.end());
    for (FrameTime t = from; t < to; ++t) {
        const int frame = cameraSolveFrame(seq, footage, *solve, t - footage.start);
        if (frame < 0 || (!out.motion.empty() && out.motion.back().first >= frame)) continue;
        const FrameTime lt = t - c.start;
        const Mat4 m = clipPlace(g, lt, 1, clipScale(g, lt, 1, lo, hi), lo, hi) * up;
        out.motion.push_back({double(frame), m});  // (its columns are USD's rows)
        if (!animated) continue;
        if (std::lround(g.p("animation", lt, 1)) != 1) return false;
        const double sec = lt / fps * g.p("anim_speed", lt, 100) / 100 + g.p("anim_offset", lt, 0);
        const double d = model.animations[0].duration;
        if (g.p("loop", lt, 1) > 0.5 && d > 0 && (sec < 0 || sec > d)) return false;
        times.push_back({double(frame), start + sec * perSecond});
    }
    if (out.motion.empty()) return false;
    if (animated) {
        // The file's time codes a solve time code (one: as the clip plays them), each frame on that line.
        double a = perSecond / fps * g.p("anim_speed", from - c.start, 100) / 100;
        if (times.size() >= 2) a = (times.back().second - times.front().second) / (times.back().first - times.front().first);
        if (!(a > 0)) return false;
        for (const auto& [f, tc] : times)
            if (std::fabs(times.front().second + (f - times.front().first) * a - tc) > 1e-6 * std::max(1.0, std::fabs(tc))) return false;
        // As USD times a reference: the solve's time code = the file's * scale * (the solve's a second / the file's) + offset.
        const double solveRate = solve->fps > 0 ? solve->fps : 24;
        out.usdScale = 1 / a / (solveRate / perSecond);
        out.usdOffset = times.front().first - times.front().second / a;
    }
    for (const usd::Prim& p : stage.layer.root.children)
        if (p.specifier == usd::Prim::Specifier::Def && p.active) out.usdPrims.push_back("/" + p.name);
    out.usdFile = file;
    return !out.usdPrims.empty();
}

std::atomic<long> gMostSampledCorners{kMostSampledCorners};

}  // namespace

void setMostSampledCornersForTesting(long corners) { gMostSampledCorners = corners > 0 ? corners : kMostSampledCorners; }

std::vector<SolvedSceneMesh> solvedSceneModels(const Project& p, const Sequence& seq, size_t track, const Clip& footage) {
    std::vector<SolvedSceneMesh> out;
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti)
        for (const Clip& c : seq.videoTracks[ti].clips) {
            if (!c.enabled || !c.isGenerator() || c.generator.type != "model3d" || std::lround(c.generator.p("camera", 0, 0)) != 1) continue;
            if (modelCameraTrack(seq, ti, c, c.start) != int(track) || clipOn(seq.videoTracks[track], c.start) != &footage) continue;
            ModelScene scene;
            ModelCamera cam;
            std::shared_ptr<const Model> model;
            if (!modelClipScene(p, seq, c, c.start, seq.width, seq.height, 1, {}, scene, cam, model)) continue;
            if (SolvedSceneMesh kept; usdReference(seq, c, footage, *model, kept)) {  // (its USD file's own layers, referenced)
                kept.name = c.name.empty() ? model->path : c.name;
                out.push_back(std::move(kept));
                continue;
            }
            const PosedTriangles& tr = scene.triangles;
            std::map<int, size_t> byMaterial;
            for (size_t t = 0; t < tr.materials.size() && t * 3 + 2 < tr.indices.size(); ++t) {
                const int mi = tr.materials[t];
                auto it = byMaterial.find(mi);
                if (it == byMaterial.end()) {
                    SolvedSceneMesh m;
                    m.name = c.name.empty() ? model->path : c.name;
                    if (mi >= 0 && size_t(mi) < model->materials.size()) {
                        const ModelMaterial& mm = model->materials[size_t(mi)];
                        m.color = mm.baseColor;
                        m.metallic = mm.metallic, m.roughness = mm.roughness;
                        m.doubleSided = mm.doubleSided;
                    }
                    it = byMaterial.emplace(mi, out.size()).first;
                    out.push_back(std::move(m));
                }
                SolvedSceneMesh& m = out[it->second];
                for (int v = 0; v < 3; ++v) {
                    const uint32_t i = tr.indices[t * 3 + size_t(v)];
                    m.indices.push_back(uint32_t(m.positions.size() / 3));
                    for (int a = 0; a < 3; ++a) {
                        m.positions.push_back(tr.positions[size_t(i) * 3 + size_t(a)]);
                        m.normals.push_back(tr.normals[size_t(i) * 3 + size_t(a)]);
                    }
                }
            }
        }
    // The 3D layers' cards seen through that solve, as they stand at their clips' first frames, their pictures at each
    // frame they play over (one picture when it does not change).
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti)
        for (const Clip& c : seq.videoTracks[ti].clips) {
            if (!c.enabled || (c.isGenerator() && c.generator.type == "model3d")) continue;
            const Effect* e = nullptr;
            for (const Effect& x : c.effects)
                if (!e && x.enabled && x.type == "layer_3d") e = &x;  // (its first, as the card is drawn by)
            if (!e || std::lround(e->p("camera", 0, 3)) != 1) continue;
            if (cameraTrackOf(seq, ti, *e, 0, c.start) != int(track) || clipOn(seq.videoTracks[track], c.start) != &footage) continue;
            // Where it stands at each of the solve's frames it plays over (its matrix's rows its axes and middle), its
            // plane then in its own space, as large as the card is at the first of them: the axes are as much longer
            // or shorter as its Width is at each frame.
            // Its pictures: the first held here and, once one differs, each that differs as a file of its own in a
            // folder of the mesh's (one picture in memory at a time, however long the clip). A frame whose picture
            // cannot be made keeps the one before.
            SolvedSceneMesh m;
            const std::shared_ptr<const CameraSolve> solve = parsedSolve(footage);
            const FrameTime from = std::max(c.start, footage.start), to = std::min(c.end(), footage.end());
            const double firstUnit = layer3dPlace(*e, from - c.start, seq.width, seq.height).unit;
            std::string last;
            double lastAt = 0;
            std::shared_ptr<QTemporaryDir> spool;
            bool spooled = true;
            auto keep = [&](double at, const std::string& pic) {
                if (!spooled) return;
                if (!spool) {
                    spool = std::make_shared<QTemporaryDir>();
                    if (!spool->isValid()) return void(spooled = false);
                }
                QFile f(spool->filePath(QString::number(m.pictures.size()) + ".png"));
                if (!f.open(QIODevice::WriteOnly) || f.write(pic.data(), qint64(pic.size())) != qint64(pic.size()) || !f.flush())
                    return void(spooled = false);
                m.pictures.push_back({at, f.fileName().toStdString()});
            };
            for (FrameTime t = from; solve && t < to; ++t) {
                const int frame = cameraSolveFrame(seq, footage, *solve, t - footage.start);
                if (frame < 0 || (!m.motion.empty() && m.motion.back().first >= frame)) continue;
                const Layer3DPlace at = layer3dPlace(*e, t - c.start, seq.width, seq.height);
                if (std::string pic = cardPicturePng(p, seq, ti, c, t); !pic.empty() && pic != last) {
                    if (last.empty()) {
                        m.picture = pic, lastAt = frame;  // (the first: held, as most cards have no other)
                    } else {
                        if (m.pictures.empty()) keep(lastAt, m.picture);
                        keep(double(frame), pic);
                    }
                    last = std::move(pic);
                }
                const double k = firstUnit > 0 ? at.unit / firstUnit : 1;
                m.motion.push_back({double(frame), {at.axisU[0] * k, at.axisU[1] * k, at.axisU[2] * k, 0, at.axisV[0] * k, at.axisV[1] * k, at.axisV[2] * k, 0,
                                                    at.normal[0] * k, at.normal[1] * k, at.normal[2] * k, 0, at.origin[0], at.origin[1], at.origin[2], 1}});
            }
            Layer3DPlace place = layer3dPlace(*e, 0, seq.width, seq.height);
            if (!m.motion.empty()) {
                place.origin = {0, 0, 0}, place.axisU = {1, 0, 0}, place.axisV = {0, 1, 0}, place.normal = {0, 0, 1};
                place.unit = firstUnit;
            }
            std::shared_ptr<const Model> plane;
            const PosedTriangles tr = layer3dTriangles(place, plane, float(std::clamp(e->p("rough", 0, 50) / 100, 0.0, 1.0)));
            if (!spooled) {
                m.pictures.clear();  // (no room for them: the first throughout)
            } else if (!m.pictures.empty()) {
                m.picture.clear(), m.spool = spool;
            }
            if (m.picture.empty() && m.pictures.empty()) m.picture = cardPicturePng(p, seq, ti, c, from < to ? from : c.start);
            m.card = true;
            m.name = c.name;
            m.color = {1, 1, 1, 1};
            m.roughness = float(std::clamp(e->p("rough", 0, 50) / 100, 0.0, 1.0));
            m.doubleSided = true;
            m.positions = tr.positions, m.normals = tr.normals, m.uvs = tr.uvs;
            m.indices = tr.indices;
            out.push_back(std::move(m));
        }
    // The 3D titles over that footage (seen through their own cameras), at each of the solve's frames they play over.
    // Each corner is placed on the solved camera's ray through where the picture shows it (the title's own camera,
    // then its clip's transform), at the median depth of the solve's points in front of the solved camera there, as
    // much nearer or further than the middle of its letters' faces as it is in the title's own space, times the scale
    // the title is placed at; so through any lens and any transform every corner is where the picture shows it, and
    // through the same lens with no transform the title is in proportion. Its place at each frame is its transform's
    // time samples (the turn, scale and move that best carry its first frame's corners to that frame's, mirrored at a
    // frame mirrored otherwise than the first); where that leaves a corner more than 1e-4 px from where the picture
    // shows it (its letters animate, or another lens bends it), its points and normals are written at every frame too
    // (at fewer, evenly spaced, past kMostSampledCorners),
    // and a frame whose letters make other triangles (letters that come and go) has its own triangles and colours. Its
    // triangles are turned to run round their normals in its own space, so its faces stay outward as USD reads a mesh
    // (a transform whose determinant is negative turns the winding round).
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti)
        for (const Clip& c : seq.videoTracks[ti].clips) {
            if (!c.enabled || !c.isGenerator() || c.generator.type != "title3d" || !c.generator.s("camera_file").empty()) continue;
            if (cameraTrackOf(seq, ti, c.generator, 0, c.start) != int(track) || clipOn(seq.videoTracks[track], c.start) != &footage) continue;
            const std::shared_ptr<const CameraSolve> solve = parsedSolve(footage);
            if (!solve) continue;
            auto inCamera = [](const ModelCamera& cam, double x, double y, double z) {
                const double d[3] = {x - cam.C[0], y - cam.C[1], z - cam.C[2]};
                return std::array<double, 3>{cam.R[0] * d[0] + cam.R[1] * d[1] + cam.R[2] * d[2], cam.R[3] * d[0] + cam.R[4] * d[1] + cam.R[5] * d[2],
                                             cam.R[6] * d[0] + cam.R[7] * d[1] + cam.R[8] * d[2]};
            };
            auto onScreen = [](const ModelCamera& cam, const std::array<double, 3>& q, double& u, double& v) {
                u = cam.screen[0] * q[0] / q[2] + cam.screen[1] * q[1] / q[2] + cam.screen[2];
                v = cam.screen[3] * q[0] / q[2] + cam.screen[4] * q[1] / q[2] + cam.screen[5];
            };
            // One frame of it: each corner (in the order of its triangles' corners) and its normal in the scene, the
            // solved camera there, whether the picture is mirrored, which of its triangles run against their normals in
            // the title's own space, and each corner's colour.
            struct Placed {
                double tc = 0;
                std::vector<double> X, N;
                ModelCamera sc;
                bool mirrored = false;
                std::vector<char> against;
                std::vector<float> colors;
            };
            Title3DMesh first;
            auto placeAt = [&](FrameTime t, Placed& out, Title3DMesh& mesh) {
                ModelCamera& sc = out.sc;
                double groundY = 0;
                bool onGround = false;
                if (!title3dMesh(c.generator, double(t - c.start), seq.width, seq.height, c.duration, seq.fpsValue(), mesh) ||
                    !clipCamera(p, seq, c, c.generator, t, 1, int(ti), 1, sc, groundY, onGround, nullptr))
                    return false;
                const ModelCamera& tc = mesh.camera;
                // (the middle of its faces' box: of the whole title's where it has no faces)
                const PosedTriangles& tr = mesh.triangles;
                std::array<double, 3> lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
                const bool faces = std::find(mesh.onFace.begin(), mesh.onFace.end(), 1) != mesh.onFace.end();
                for (size_t i = 0; i < tr.indices.size(); ++i)
                    if (!faces || (i / 3 < mesh.onFace.size() && mesh.onFace[i / 3]))
                        for (size_t a = 0; a < 3; ++a)
                            lo[a] = std::min(lo[a], double(tr.positions[tr.indices[i] * 3 + a])), hi[a] = std::max(hi[a], double(tr.positions[tr.indices[i] * 3 + a]));
                if (!(lo[0] <= hi[0])) return false;
                const std::array<double, 3> qm = inCamera(tc, (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2);
                if (!(qm[2] > 0)) return false;
                double u0, v0;
                onScreen(tc, qm, u0, v0);
                // The clip's transform (an affine map of its picture) about that point.
                const double W = seq.width, H = seq.height;
                double U0, V0, Ux, Uy, Vx, Vy;
                if (!clipFrameToSequence(p, seq, c, t, u0 / W, v0 / H, U0, V0) || !clipFrameToSequence(p, seq, c, t, (u0 + 1) / W, v0 / H, Ux, Uy) ||
                    !clipFrameToSequence(p, seq, c, t, u0 / W, (v0 + 1) / H, Vx, Vy))
                    return false;
                const double ax = Ux - U0, ay = Uy - V0, bx = Vx - U0, by = Vy - V0;
                const double grow = std::sqrt(std::fabs(ax * by - ay * bx));
                const std::array<double, 6>& S = sc.screen;
                const double det = S[0] * S[4] - S[1] * S[3];
                if (!(std::fabs(det) > 0) || !(grow > 0)) return false;
                std::vector<double> depths;
                for (const auto& pt : solve->points)
                    if (const double z = inCamera(sc, pt.X.x, pt.X.y, pt.X.z)[2]; z > 0) depths.push_back(z);
                double D = 1;
                if (!depths.empty()) {
                    std::sort(depths.begin(), depths.end());
                    const size_t n = depths.size();
                    D = n % 2 ? depths[n / 2] : (depths[n / 2 - 1] + depths[n / 2]) / 2;
                }
                // (scene units a unit of the title's space: a unit at its middle's depth spans as many pixels as one of
                // the solved scene's does at D)
                const double ft = std::sqrt(std::fabs(tc.screen[0] * tc.screen[4] - tc.screen[1] * tc.screen[3]));
                const double k = grow * ft * D / (qm[2] * std::sqrt(std::fabs(det)));
                // A point of the title's camera space into the scene.
                auto map = [&](const std::array<double, 3>& q) {
                    double u, v;
                    onScreen(tc, q, u, v);
                    const double U = U0 + ax * (u - u0) + bx * (v - v0) - S[2], V = V0 + ay * (u - u0) + by * (v - v0) - S[5];
                    const double xs = (U * S[4] - V * S[1]) / det, ys = (V * S[0] - U * S[3]) / det;
                    const double d = D + k * (q[2] - qm[2]);
                    const double qs[3] = {d * xs, d * ys, d};
                    return std::array<double, 3>{sc.C[0] + sc.R[0] * qs[0] + sc.R[3] * qs[1] + sc.R[6] * qs[2],
                                                 sc.C[1] + sc.R[1] * qs[0] + sc.R[4] * qs[1] + sc.R[7] * qs[2],
                                                 sc.C[2] + sc.R[2] * qs[0] + sc.R[5] * qs[1] + sc.R[8] * qs[2]};
                };
                // Normals through the map's own derivative about the middle (its inverse transpose), so a mirrored or
                // stretched title's normals stay square to its faces.
                double J[9];
                const double hstep = 1e-4 * qm[2];
                for (int a = 0; a < 3; ++a) {
                    std::array<double, 3> qa = qm, qb = qm;
                    qa[size_t(a)] += hstep, qb[size_t(a)] -= hstep;
                    const std::array<double, 3> A = map(qa), B = map(qb);
                    for (int r = 0; r < 3; ++r) J[r * 3 + a] = (A[size_t(r)] - B[size_t(r)]) / (2 * hstep);
                }
                const double cof[9] = {J[4] * J[8] - J[5] * J[7], J[5] * J[6] - J[3] * J[8], J[3] * J[7] - J[4] * J[6],
                                       J[2] * J[7] - J[1] * J[8], J[0] * J[8] - J[2] * J[6], J[1] * J[6] - J[0] * J[7],
                                       J[1] * J[5] - J[2] * J[4], J[2] * J[3] - J[0] * J[5], J[0] * J[4] - J[1] * J[3]};
                const double detJ = J[0] * cof[0] + J[1] * cof[1] + J[2] * cof[2];
                if (!(std::fabs(detJ) > 0)) return false;
                out.mirrored = detJ < 0;
                out.X.clear(), out.N.clear();
                out.X.reserve(tr.indices.size() * 3), out.N.reserve(tr.indices.size() * 3);
                for (size_t i = 0; i < tr.indices.size(); ++i) {
                    const size_t vi = tr.indices[i];
                    const std::array<double, 3> X = map(inCamera(tc, tr.positions[vi * 3], tr.positions[vi * 3 + 1], tr.positions[vi * 3 + 2]));
                    const double n[3] = {tc.R[0] * tr.normals[vi * 3] + tc.R[1] * tr.normals[vi * 3 + 1] + tc.R[2] * tr.normals[vi * 3 + 2],
                                         tc.R[3] * tr.normals[vi * 3] + tc.R[4] * tr.normals[vi * 3 + 1] + tc.R[5] * tr.normals[vi * 3 + 2],
                                         tc.R[6] * tr.normals[vi * 3] + tc.R[7] * tr.normals[vi * 3 + 1] + tc.R[8] * tr.normals[vi * 3 + 2]};
                    // (J's inverse transpose is its cofactors over its determinant)
                    double N[3];
                    for (int r = 0; r < 3; ++r) N[r] = (cof[r * 3] * n[0] + cof[r * 3 + 1] * n[1] + cof[r * 3 + 2] * n[2]) / detJ;
                    const double len = std::hypot(N[0], N[1], N[2]);
                    for (int a = 0; a < 3; ++a) {
                        out.X.push_back(X[size_t(a)]);
                        out.N.push_back(len > 0 ? N[a] / len : 0);
                    }
                }
                return true;
            };
            // Which of its triangles run against their corners' normals in the title's own space (a font whose outlines
            // run the other way leaves some: CFF's, macOS's). Decided from its own corners and normals: the scene's
            // corners come through the camera's map, whose last digits differ from one compiler's arithmetic to
            // another's (fused multiply-adds), and a sliver's turn, near nothing, with them. The own corners are the
            // font's floats: their sides are exact in doubles (corners of like size), and their cross product and its
            // dot with the normals are rounded (fused or not) by some 1e-16 of their size, far inside the margins
            // below, so a triangle is decided the same everywhere but for one lying on a margin to the last digit. A
            // triangle with next to no area there, or whose normals lie nearly in its plane, is taken as running with
            // them.
            auto againstNormals = [](const PosedTriangles& tr, std::vector<char>& against) {
                against.assign(tr.indices.size() / 3, 0);
                for (size_t i = 0; i + 2 < tr.indices.size(); i += 3) {
                    double q[3][3], nsum[3] = {0, 0, 0};
                    for (size_t k = 0; k < 3; ++k) {
                        const size_t vi = tr.indices[i + k];
                        for (size_t ax = 0; ax < 3; ++ax) {
                            q[k][ax] = double(tr.positions[vi * 3 + ax]);
                            nsum[ax] += vi * 3 + ax < tr.normals.size() ? double(tr.normals[vi * 3 + ax]) : 0.0;
                        }
                    }
                    const double e1[3] = {q[1][0] - q[0][0], q[1][1] - q[0][1], q[1][2] - q[0][2]};
                    const double e2[3] = {q[2][0] - q[0][0], q[2][1] - q[0][1], q[2][2] - q[0][2]};
                    const double g[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                    const double area = std::hypot(g[0], g[1], g[2]);
                    const double d = g[0] * nsum[0] + g[1] * nsum[1] + g[2] * nsum[2];
                    const bool decided = area > 1e-6 * std::hypot(e1[0], e1[1], e1[2]) * std::hypot(e2[0], e2[1], e2[2]) && std::fabs(d) > 1e-3 * area;
                    against[i / 3] = decided && d < 0;
                }
            };
            // Each of the solve's frames it plays over, with its own triangles there: a frame whose letters differ from
            // the first's (letters that come and go, or join and part) is written with its own. A frame where it shows
            // nothing, or cannot be placed, is written as hidden. The frames are placed one at a time: of each, only its
            // transform is kept, and what it would write in its own space (points, normals, triangles and colours)
            // while the frames kept for that hold no more than kMostSampledCorners corners in all; past that, every
            // other one of them is let go (and from then on every other frame is kept), and so on, the last frame kept
            // too. (All of them held at once in the scene's space came to some 21 GB for a 10,000-triangle title over
            // ten minutes.)
            std::vector<double> hiddenAt;
            int lastFrame = -1;
            const FrameTime from = std::max(c.start, footage.start), to = std::min(c.end(), footage.end());
            // Each frame's transform: the rotation (Horn's, through the quaternion of the largest eigenvalue), scale and
            // move that best carry the first frame's corners to this frame's, through a mirror where the picture is
            // mirrored at one and not the other (its determinant then negative, so the transform carries the mirror and
            // the triangles' turn in its own space stands). A frame with other triangles than the first's keeps the
            // transform of the frame before, its points written in it.
            struct Fit {
                double R[9], s, T[3];
                double flip = 1;  // -1: its own z mirrored before the rotation
            };
            struct Sample {
                double tc = 0;
                size_t at = 0;  // (the how-manyth frame placed)
                std::vector<float> pts, nrm, colors;
                std::vector<uint32_t> ix;
            };
            const size_t mostCorners = size_t(std::max(1L, gMostSampledCorners.load()));
            SolvedSceneMesh m;
            size_t nv = 0;
            std::vector<double> P;
            double pp = 0;
            bool mirrored0 = false;
            std::vector<float> colors0;
            std::vector<uint32_t> indices0;
            std::vector<Fit> fits;
            std::vector<Sample> kept;
            std::optional<Sample> pending;  // (the last frame placed, when it is not one kept)
            size_t keptCorners = 0, every = 1;
            bool exact = true, turnsChange = false, coloursChange = false;
            for (FrameTime t = from; t < to; ++t) {
                const int frame = cameraSolveFrame(seq, footage, *solve, t - footage.start);
                if (frame <= lastFrame) continue;
                lastFrame = frame;
                Placed f;
                Title3DMesh mesh;
                if (!placeAt(t, f, mesh) || f.X.empty()) {
                    hiddenAt.push_back(frame);
                    continue;
                }
                f.tc = frame;
                {
                    const PosedTriangles& tr = mesh.triangles;
                    againstNormals(tr, f.against);
                    f.colors.reserve(tr.indices.size() * 3);
                    for (size_t i = 0; i < tr.indices.size(); ++i)
                        for (size_t a = 0; a < 3; ++a) f.colors.push_back(tr.indices[i] * 4 + a < tr.colors.size() ? tr.colors[tr.indices[i] * 4 + a] : 1.0f);
                }
                if (fits.empty()) {
                    // Its own space: the scene's at its first frame, about the middle of its corners there.
                    first = std::move(mesh);
                    nv = f.X.size() / 3;
                    double c0[3] = {0, 0, 0};
                    for (size_t i = 0; i < nv; ++i)
                        for (int a = 0; a < 3; ++a) c0[a] += f.X[i * 3 + size_t(a)] / double(nv);
                    P.resize(nv * 3);
                    for (size_t i = 0; i < nv * 3; ++i) P[i] = f.X[i] - c0[i % 3], pp += P[i] * P[i];
                    if (!(pp > 0)) break;
                    m.title = true;
                    m.name = c.name.empty() ? c.generator.s("text") : c.name;
                    m.doubleSided = true;
                    if (first.model && !first.model->materials.empty()) m.roughness = first.model->materials[0].roughness, m.metallic = first.model->materials[0].metallic;
                    double sum[3] = {0, 0, 0};
                    for (size_t i = 0; i < nv; ++i)
                        for (int a = 0; a < 3; ++a) {
                            m.positions.push_back(float(P[i * 3 + size_t(a)]));
                            m.normals.push_back(float(f.N[i * 3 + size_t(a)]));
                            sum[a] += f.colors[i * 3 + size_t(a)];
                        }
                    m.colors = f.colors;
                    m.color = {float(sum[0] / double(nv)), float(sum[1] / double(nv)), float(sum[2] / double(nv)), float(std::clamp(first.opacity, 0.0, 1.0))};
                    mirrored0 = f.mirrored;
                    colors0 = f.colors;
                }
                Fit fit;
                if (f.X.size() != nv * 3) {
                    fit = fits.back();  // (the first frame always has the first's triangles)
                    exact = false;
                } else {
                    fit.flip = f.mirrored != mirrored0 ? -1 : 1;
                    auto own = [&](size_t i, int a) { return a == 2 ? fit.flip * P[i * 3 + 2] : P[i * 3 + size_t(a)]; };
                    for (int a = 0; a < 3; ++a) {
                        fit.T[a] = 0;
                        for (size_t i = 0; i < nv; ++i) fit.T[a] += f.X[i * 3 + size_t(a)] / double(nv);
                    }
                    double Sm[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
                    for (size_t i = 0; i < nv; ++i)
                        for (int a = 0; a < 3; ++a)
                            for (int b = 0; b < 3; ++b) Sm[a * 3 + b] += own(i, a) * (f.X[i * 3 + size_t(b)] - fit.T[b]);
                    const double xx = Sm[0], xy = Sm[1], xz = Sm[2], yx = Sm[3], yy = Sm[4], yz = Sm[5], zx = Sm[6], zy = Sm[7], zz = Sm[8];
                    const std::vector<double> Nm{xx + yy + zz, yz - zy,      zx - xz,       xy - yx,       yz - zy, xx - yy - zz, xy + yx,       zx + xz,
                                                 zx - xz,      xy + yx,      -xx + yy - zz, yz + zy,       xy - yx, zx + xz,      yz + zy,       -xx - yy + zz};
                    std::vector<double> values, vecs;
                    symmetricEigen(Nm, 4, values, vecs);
                    double qw = vecs[3], qx = vecs[7], qy = vecs[11], qz = vecs[15];
                    const double ql = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
                    qw /= ql, qx /= ql, qy /= ql, qz /= ql;
                    const double R[9] = {1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - qw * qz),     2 * (qx * qz + qw * qy),
                                         2 * (qx * qy + qw * qz),     1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - qw * qx),
                                         2 * (qx * qz - qw * qy),     2 * (qy * qz + qw * qx),     1 - 2 * (qx * qx + qy * qy)};
                    std::copy(R, R + 9, fit.R);
                    double yr = 0;
                    for (size_t i = 0; i < nv; ++i)
                        for (int a = 0; a < 3; ++a)
                            yr += (f.X[i * 3 + size_t(a)] - fit.T[a]) * (R[a * 3] * own(i, 0) + R[a * 3 + 1] * own(i, 1) + R[a * 3 + 2] * own(i, 2));
                    fit.s = yr / pp;
                    // (how far that leaves each corner from where the picture shows it)
                    for (size_t i = 0; i < nv && exact; ++i) {
                        std::array<double, 3> Y;
                        for (int a = 0; a < 3; ++a) Y[size_t(a)] = fit.T[a] + fit.s * (R[a * 3] * own(i, 0) + R[a * 3 + 1] * own(i, 1) + R[a * 3 + 2] * own(i, 2));
                        const std::array<double, 3> qa = inCamera(f.sc, Y[0], Y[1], Y[2]), qb = inCamera(f.sc, f.X[i * 3], f.X[i * 3 + 1], f.X[i * 3 + 2]);
                        double ua, va, ub, vb;
                        onScreen(f.sc, qa, ua, va);
                        onScreen(f.sc, qb, ub, vb);
                        exact = qa[2] > 0 && std::hypot(ua - ub, va - vb) <= 1e-4;
                    }
                    if (!(fit.s > 0)) {
                        if (fits.empty()) break;
                        fit = fits.back(), exact = false;
                    }
                }
                fits.push_back(fit);
                std::array<double, 16> M{};
                for (int r = 0; r < 3; ++r)
                    for (int cc = 0; cc < 3; ++cc) M[size_t(r * 4 + cc)] = fit.s * fit.R[cc * 3 + r] * (r == 2 ? fit.flip : 1);
                M[12] = fit.T[0], M[13] = fit.T[1], M[14] = fit.T[2], M[15] = 1;
                m.motion.push_back({f.tc, M});
                // Its triangles, turned so its corners run round its normals (outward) in its own space as the
                // transform has it: where the title runs against its normals, or the picture is mirrored, or the
                // transform mirrors (its own z), one of those and not the others' pairs.
                Sample here;
                here.tc = f.tc, here.at = fits.size() - 1;
                std::vector<uint32_t>& ix = here.ix;
                ix.resize(f.X.size() / 3);
                for (size_t i = 0; i < ix.size(); ++i) ix[i] = uint32_t(i);
                const bool turn = f.mirrored != (fit.flip < 0);
                for (size_t tt = 0; tt + 2 < ix.size(); tt += 3)
                    if ((tt / 3 < f.against.size() && f.against[tt / 3]) != turn) std::swap(ix[tt + 1], ix[tt + 2]);
                if (here.at == 0) indices0 = ix;
                turnsChange = turnsChange || ix != indices0;
                coloursChange = coloursChange || f.colors != colors0;
                // (its corners and normals in its own space at that frame: the transform undone)
                const size_t n = f.X.size() / 3;
                here.pts.resize(n * 3), here.nrm.resize(n * 3);
                for (size_t i = 0; i < n; ++i)
                    for (int a = 0; a < 3; ++a) {
                        double x = 0, nn = 0;
                        for (int b = 0; b < 3; ++b) x += fit.R[b * 3 + a] * (f.X[i * 3 + size_t(b)] - fit.T[b]), nn += fit.R[b * 3 + a] * f.N[i * 3 + size_t(b)];
                        const double flip = a == 2 ? fit.flip : 1;
                        here.pts[i * 3 + size_t(a)] = float(flip * x / fit.s);
                        here.nrm[i * 3 + size_t(a)] = float(flip * nn);
                    }
                here.colors = std::move(f.colors);
                if (here.at % every != 0) {
                    pending = std::move(here);
                    continue;
                }
                pending.reset();
                keptCorners += n;
                kept.push_back(std::move(here));
                while (keptCorners > mostCorners && kept.size() > 1) {
                    every *= 2;
                    kept.erase(std::remove_if(kept.begin(), kept.end(), [every](const Sample& k) { return k.at % every != 0; }), kept.end());
                    keptCorners = 0;
                    for (const Sample& k : kept) keptCorners += k.pts.size() / 3;
                }
            }
            if (fits.empty()) continue;
            if (pending) kept.push_back(std::move(*pending));
            m.indices = indices0;
            for (Sample& k : kept) {
                if (turnsChange) m.indexSamples.push_back({k.tc, std::move(k.ix)});
                if (coloursChange) m.colorSamples.push_back({k.tc, std::move(k.colors)});
                if (exact) continue;
                m.pointSamples.push_back({k.tc, std::move(k.pts)});
                m.normalSamples.push_back({k.tc, std::move(k.nrm)});
            }
            kept.clear();
            // (hidden where it shows nothing: each time code shown or not, from the first that changes)
            if (!hiddenAt.empty()) {
                for (const auto& [tc, M] : m.motion) m.shownSamples.push_back({tc, true});
                for (double h : hiddenAt) m.shownSamples.push_back({h, false});
                std::sort(m.shownSamples.begin(), m.shownSamples.end());
            }
            out.push_back(std::move(m));
        }
    return out;
}

Image renderModelClip(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, int w, int h, double scale,
                      const std::function<Image(int track)>& trackLayer, std::vector<float>* depth, std::string* error,
                      const std::function<Image(int track, FrameTime at)>& trackLayerAt, bool draft) {
    if (std::lround(c.generator.p("shape", t - c.start, 0)) == 0 && isSplatFile(c.generator.s("file"))) {
        // (already in the values the splats were trained on, as the other generators draw)
        std::shared_ptr<const SplatCloud> cloud;
        Mat4 place;
        ModelCamera cam;
        SplatRenderOptions options;
        if (!splatClipScene(p, seq, c, t, scale, cloud, place, cam, options, error, draft)) {
            if (depth) depth->assign(size_t(std::max(0, w)) * size_t(std::max(0, h)), 0.0f);
            return Image(std::max(1, w), std::max(1, h));
        }
        return renderSplats(*cloud, place, cam, w, h, depth, options);
    }
    ModelScene scene;
    ModelCamera cam;
    std::shared_ptr<const Model> model;
    if (!modelClipScene(p, seq, c, t, w, h, scale, trackLayer, scene, cam, model, error, trackLayerAt)) {
        if (depth) depth->assign(size_t(std::max(0, w)) * size_t(std::max(0, h)), 0.0f);
        return Image(std::max(1, w), std::max(1, h));
    }
    // An open surface made from its settings (render/SurfaceInputs.h), over one of its materials or all of them.
    if (const FrameTime lt = t - c.start; usesSurface(c.generator, lt)) {
        scene.surface = settingsSurface(c.generator, lt, seq);
        scene.surfaceMaterial = int(std::lround(c.generator.p("pbr_material", lt, 0))) - 1;
        if (scene.surface && scene.surface->inputs[OpenPbrMaterial::GeometryNormal].textured()) fillTangents(scene.triangles);
    }
    // Its scene of shadows: the cards and other models seen through the same kind of camera (its settings' light takes
    // their shadows even when it casts none itself), when a light of it can take them.
    const bool settingsLight = std::lround(c.generator.p("light_kind", t - c.start, 0)) != 3;
    if (std::any_of(scene.lights.begin(), scene.lights.end(),
                    [&](const ModelLight& l) { return l.kind != ModelLight::Kind::Point && l.intensity > 0 && (l.shadows || settingsLight); })) {
        const SceneShadows sh = sceneShadows(p, seq, t, shadowWorldOf(seq, c, c.generator, t), {}, trackLayer, &c);
        if (sh.world) {
            scene.shadowWorld = sh.world;
            if (auto it = sh.ground.find(c.id); it != sh.ground.end()) scene.groundCasters = it->second;
            if (settingsLight)
                for (ModelLight& l : scene.lights) l.shadows = true;
        }
    }
    std::vector<float> own;
    const Clip* camera = depth ? nullptr : lensCamera(seq, c, c.generator, t);
    Image img = renderModel(scene, cam, w, h, depth ? depth : camera ? &own : nullptr);
    if (camera) {
        // Used flat through the scene's camera with its depth of field on: blurred by its lens here, in the linear
        // light it was drawn in (merged by depth, it is blurred with the rest where they are merged).
        const WorkingSpaceScope linear(&linearColorSpace(Primaries::Bt709));
        const SceneGradingScope ungraded(nullptr);
        cameraDepthOfField(p, seq, *camera, t, scale, img, own);
    }
    // Linear light into Rec.709 (as the other generators draw), straight then premultiplied again.
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < img.width; ++x) {
                float* q = img.at(x, y);
                if (q[3] <= 0) continue;
                for (int k = 0; k < 3; ++k) q[k] = float(fromLinear(Transfer::Bt1886, std::max(0.0, double(q[k] / q[3])))) * q[3];
            }
    });
    return img;
}

}  // namespace montage
