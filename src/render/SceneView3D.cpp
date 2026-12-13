// Montage — what a sequence's 3D scene holds at a frame, for the 3D Scene View (render/SceneView3D.h).
#include "render/SceneView3D.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

#include "media/CameraSolve.h"
#include "media/Model3D.h"
#include "render/ClipAnalysis.h"
#include "render/Layer3D.h"
#include "render/ModelClip.h"
#include "render/Title3D.h"

namespace montage {

namespace {

using V3 = std::array<double, 3>;
constexpr double kDeg = 3.14159265358979323846 / 180;

V3 sub(const V3& a, const V3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(const V3& a) { return std::sqrt(dot(a, a)); }

const Clip* clipOn(const Track& track, FrameTime t) {
    for (const Clip& c : track.clips)
        if (c.enabled && t >= c.start && t < c.end()) return &c;
    return nullptr;
}

// The first 3D Layer a clip is drawn by (its node's), as the scene of shadows takes it.
const Effect* firstLayer3D(const Clip& k) {
    for (const Effect& x : k.effects)
        if (x.enabled && x.node == 0 && x.type == "layer_3d") return &x;
    return nullptr;
}

std::string titleWorld(const Clip& c) {
    const std::string file = c.generator.s("camera_file");
    return file.empty() ? "front" : "file:" + file;
}

// Each enabled clip on an unmuted video track at t, with its track.
template <typename F>
void eachClipAt(const Sequence& seq, FrameTime t, F&& f) {
    for (size_t i = 0; i < seq.videoTracks.size(); ++i) {
        const Track& track = seq.videoTracks[i];
        if (track.muted) continue;
        for (const Clip& k : track.clips)
            if (k.enabled && t >= k.start && t < k.end()) f(k, int(i));
    }
}

// The camera in front of the frame a Camera clip left as it is sees through (35° across), on the sequence's picture.
void frontCameraOf(const Sequence& seq, ModelCamera& cam) {
    const double W = seq.width, H = seq.height;
    const double f = (W / 2) / std::tan(35 * kDeg / 2);
    cam.R = {1, 0, 0, 0, -1, 0, 0, 0, -1};
    cam.C = {0, 0, f};
    cam.screen = {f, 0, W / 2, 0, f, H / 2};
    cam.nearZ = 1;
}

// The light an effect's settings make about `mid` and `size`, as an item.
SceneViewItem lightItem(const Effect& g, FrameTime lt, const SceneViewItem& of, const V3& mid, double size) {
    SceneViewItem l;
    l.kind = SceneViewItem::Kind::Light;
    l.clip = of.clip, l.track = of.track, l.effect = of.effect, l.name = of.name;
    const ModelLight light = settingsLight(g, lt, mid, size);
    l.lightKind = light.kind;
    l.lightMid = mid, l.lightSize = size;
    l.at = light.position;
    return l;
}

// The 3D title's middle (the middle of its letters' bounds) with `g`'s settings at its frame lt.
bool titleMiddle(const Sequence& seq, const Clip& k, const Effect& g, FrameTime lt, V3& mid, V3* lo = nullptr, V3* hi = nullptr) {
    Title3DMesh mesh;
    if (!title3dMesh(g, double(lt), seq.width, seq.height, k.duration, seq.fpsValue(), mesh)) return false;
    V3 a, b;
    if (!modelBounds(mesh.triangles, a, b)) return false;
    mid = {(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2};
    if (lo) *lo = a;
    if (hi) *hi = b;
    return true;
}

const Clip* clipById(const Sequence& seq, Id id) {
    for (const Track& track : seq.videoTracks)
        for (const Clip& k : track.clips)
            if (k.id == id) return &k;
    return nullptr;
}

const Effect* effectOf(const Clip& k, Id effect) {
    if (effect == 0) return &k.generator;
    for (const Effect& e : k.effects)
        if (e.id == effect) return &e;
    return nullptr;
}

// A parameter's keyed value at lt (what the Inspector sets), and its value there.
double keyedValue(const Effect& e, const std::string& name, FrameTime lt, double def) {
    const auto it = e.params.find(name);
    return it == e.params.end() ? def : it->second.keyedAt(lt);
}

}  // namespace

std::vector<std::string> sceneViewWorlds(const Project& p, const Sequence& seq, FrameTime t) {
    std::vector<std::string> front, solves, files;
    auto add = [&](const std::string& w) {
        std::vector<std::string>& to = w == "front" ? front : w.rfind("solve:", 0) == 0 ? solves : files;
        if (w != "solve:-1" && std::find(to.begin(), to.end(), w) == to.end()) to.push_back(w);
    };
    eachClipAt(seq, t, [&](const Clip& k, int ti) {
        if (k.isGenerator() && k.generator.type == "model3d") add(shadowWorldOf(seq, k, k.generator, t));
        else if (k.isGenerator() && k.generator.type == "camera3d") add("front");
        else if (title3dInScene(seq, k, t)) add(titleWorld(k));
        if (const Effect* l = firstLayer3D(k)) add(shadowWorldOf(seq, k, *l, t));
        if (parsedCameraSolve(k)) add("solve:" + std::to_string(ti));
    });
    (void)p;
    std::vector<std::string> all = front;
    std::sort(solves.begin(), solves.end());
    all.insert(all.end(), solves.begin(), solves.end());
    all.insert(all.end(), files.begin(), files.end());
    return all;
}

SceneView3D sceneView3D(const Project& p, const Sequence& seq, FrameTime t, const std::string& world) {
    SceneView3D v;
    v.world = world;
    const double W = seq.width, H = seq.height;

    // The camera the scene is seen through, and a solve's points and path.
    if (world == "front") {
        v.haveCamera = true;
        v.pictureWidth = W, v.pictureHeight = H;
        if (const Clip* cc = sceneCameraClip(seq, t)) {
            sceneCamera(p, seq, *cc, t, 1, v.camera);
            SceneViewItem c;
            c.kind = SceneViewItem::Kind::Camera;
            c.clip = cc->id, c.name = cc->name;
            for (size_t i = 0; i < seq.videoTracks.size(); ++i)
                if (clipOn(seq.videoTracks[i], t) == cc) c.track = int(i);
            c.camera = v.camera, c.pictureWidth = W, c.pictureHeight = H;
            c.at = v.camera.C;
            v.items.push_back(c);
        } else {
            frontCameraOf(seq, v.camera);
        }
    } else if (world.rfind("solve:", 0) == 0) {
        const int track = std::atoi(world.c_str() + 6);
        const Clip* footage = track >= 0 && size_t(track) < seq.videoTracks.size() ? clipOn(seq.videoTracks[size_t(track)], t) : nullptr;
        const std::shared_ptr<const CameraSolve> solve = footage ? parsedCameraSolve(*footage) : nullptr;
        if (solve) {
            for (const SolvedPoint& pt : solve->points) v.points.push_back({pt.X.x, pt.X.y, pt.X.z});
            const int frame = cameraSolveFrame(seq, *footage, *solve, t - footage->start);
            for (size_t i = 0; i < solve->cameras.size(); ++i) {
                const SolvedCamera& sc = solve->cameras[i];
                if (!sc.valid) continue;
                if (int(i) == frame) v.pathNow = int(v.path.size());
                v.path.push_back({sc.C.x, sc.C.y, sc.C.z});
            }
            if (frame >= 0 && solve->cameras[size_t(frame)].valid) {
                const SolvedCamera& sc = solve->cameras[size_t(frame)];
                const double f = solve->focalAt(frame);
                v.haveCamera = true;
                v.camera.R = sc.R;
                v.camera.C = {sc.C.x, sc.C.y, sc.C.z};
                v.camera.screen = {f, 0, solve->width / 2.0, 0, f, solve->height / 2.0};
                v.camera.nearZ = 1e-6;
                v.pictureWidth = solve->width, v.pictureHeight = solve->height;
            }
        }
    }

    eachClipAt(seq, t, [&](const Clip& k, int ti) {
        const FrameTime lt = t - k.start;
        SceneViewItem item;
        item.clip = k.id, item.track = ti, item.name = k.name;
        if (k.isGenerator() && k.generator.type == "model3d" && shadowWorldOf(seq, k, k.generator, t) == world) {
            Mat4 place;
            V3 lo, hi;
            bool splats = false;
            if (!modelClipPlacement(seq, k, t, place, lo, hi, splats)) return;
            item.kind = splats ? SceneViewItem::Kind::Splats : SceneViewItem::Kind::Model;
            V3 wlo{1e300, 1e300, 1e300}, whi{-1e300, -1e300, -1e300};
            for (int corner = 0; corner < 8; ++corner) {
                const V3 q = transformPoint(place, {corner & 1 ? hi[0] : lo[0], corner & 2 ? hi[1] : lo[1], corner & 4 ? hi[2] : lo[2]});
                item.corners.push_back(q);
                for (size_t a = 0; a < 3; ++a) wlo[a] = std::min(wlo[a], q[a]), whi[a] = std::max(whi[a], q[a]);
            }
            const V3 mid{(wlo[0] + whi[0]) / 2, (wlo[1] + whi[1]) / 2, (wlo[2] + whi[2]) / 2};
            item.at = transformPoint(place, {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2});
            // (seen through a file's camera it stands where the file puts it)
            item.movable = std::lround(k.generator.p("camera", lt, 0)) != 2;
            v.items.push_back(item);
            const Effect& g = k.generator;
            if (!splats && std::lround(g.p("light_kind", lt, 0)) != 3 && g.p("light_strength", lt, 100) > 0)
                v.items.push_back(lightItem(g, lt, item, mid, std::max({whi[0] - wlo[0], whi[1] - wlo[1], whi[2] - wlo[2]})));
        } else if (k.isGenerator() && k.generator.type == "title3d" && titleWorld(k) == world && title3dInScene(seq, k, t)) {
            V3 mid, lo, hi;
            if (!titleMiddle(seq, k, k.generator, lt, mid, &lo, &hi)) return;
            item.kind = SceneViewItem::Kind::Title;
            for (int corner = 0; corner < 8; ++corner)
                item.corners.push_back({corner & 1 ? hi[0] : lo[0], corner & 2 ? hi[1] : lo[1], corner & 4 ? hi[2] : lo[2]});
            item.at = mid;
            v.items.push_back(item);
        }
        if (const Effect* l = firstLayer3D(k); l && shadowWorldOf(seq, k, *l, t) == world) {
            const Layer3DPlace pl = layer3dPlace(*l, lt, W, H);
            item.kind = SceneViewItem::Kind::Card;
            item.effect = l->id;
            item.corners = {pl.point(0, 0), pl.point(W, 0), pl.point(W, H), pl.point(0, H)};
            item.at = pl.origin;
            item.movable = true;
            v.items.push_back(item);
            if (l->p("lit", lt, 0) > 0.5) v.items.push_back(lightItem(*l, lt, item, pl.origin, W * pl.unit));
        }
        // (a file's camera: the first a card or model in that world sees through)
        if (!v.haveCamera && world.rfind("file:", 0) == 0) {
            const Effect* g = k.isGenerator() && k.generator.type == "model3d" ? &k.generator : firstLayer3D(k);
            if (g && shadowWorldOf(seq, k, *g, t) == world && effectCamera(p, seq, k, *g, t, 1, v.camera)) {
                v.haveCamera = true;
                v.pictureWidth = W, v.pictureHeight = H;
            }
        }
    });

    // Its bounds: the middle nine tenths of the solve's points (one far off does not shrink the rest), the path, the
    // items and the camera.
    auto grow = [&](const V3& q) {
        if (!std::isfinite(q[0]) || !std::isfinite(q[1]) || !std::isfinite(q[2])) return;
        if (!v.bounded) v.lo = v.hi = q, v.bounded = true;
        for (size_t a = 0; a < 3; ++a) v.lo[a] = std::min(v.lo[a], q[a]), v.hi[a] = std::max(v.hi[a], q[a]);
    };
    if (!v.points.empty()) {
        V3 lo, hi;
        for (size_t a = 0; a < 3; ++a) {
            std::vector<double> c;
            c.reserve(v.points.size());
            for (const V3& q : v.points) c.push_back(q[a]);
            std::sort(c.begin(), c.end());
            lo[a] = c[c.size() / 20], hi[a] = c[c.size() - 1 - c.size() / 20];
        }
        grow(lo), grow(hi);
    }
    for (const V3& q : v.path) grow(q);
    for (const SceneViewItem& it : v.items) {
        grow(it.at);
        for (const V3& q : it.corners) grow(q);
    }
    if (v.haveCamera) grow(v.camera.C);
    return v;
}

ModelCamera SceneOrbit::camera(int w, int h) const {
    const double cp = std::cos(pitch), sp = std::sin(pitch);
    const V3 back{cp * std::sin(yaw), sp, cp * std::cos(yaw)};
    // Right is level, up across both.
    V3 right{back[2], 0, -back[0]};
    const double rl = length(right);
    right = rl > 1e-12 ? V3{right[0] / rl, 0, right[2] / rl} : V3{1, 0, 0};
    const V3 up{back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2], back[0] * right[1] - back[1] * right[0]};
    ModelCamera cam;
    cam.R = {right[0], right[1], right[2], -up[0], -up[1], -up[2], -back[0], -back[1], -back[2]};
    cam.C = {target[0] + back[0] * distance, target[1] + back[1] * distance, target[2] + back[2] * distance};
    const double f = (std::max(1, h) / 2.0) / std::tan(std::clamp(fov, 1.0, 170.0) * kDeg / 2);
    cam.screen = {f, 0, w / 2.0, 0, f, h / 2.0};
    cam.nearZ = std::max(1e-9, distance * 1e-4);
    return cam;
}

void SceneOrbit::frame(const SceneView3D& view) {
    if (!view.bounded) return;
    target = {(view.lo[0] + view.hi[0]) / 2, (view.lo[1] + view.hi[1]) / 2, (view.lo[2] + view.hi[2]) / 2};
    const double radius = std::max(1e-6, length(sub(view.hi, view.lo)) / 2);
    distance = radius / std::sin(std::clamp(fov, 1.0, 170.0) * kDeg / 2) * 1.1;
}

void SceneOrbit::pan(double dx, double dy, int h) {
    const ModelCamera cam = camera(h, h);
    const double perPixel = distance / cam.screen[0];
    for (size_t a = 0; a < 3; ++a) target[a] += (-cam.R[a] * dx + cam.R[3 + a] * dy) * perPixel;
}

int pickSceneViewItem(const SceneView3D& view, const ModelCamera& cam, double x, double y, double reach) {
    int best = -1;
    double nearest = reach;
    auto seen = [&](const V3& q, double& px, double& py) { return cam.project(q, px, py); };
    auto segment = [&](const V3& a, const V3& b) {
        double ax, ay, bx, by;
        if (!seen(a, ax, ay) || !seen(b, bx, by)) return 1e300;
        const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
        const double s = l2 > 0 ? std::clamp(((x - ax) * dx + (y - ay) * dy) / l2, 0.0, 1.0) : 0;
        return std::hypot(ax + dx * s - x, ay + dy * s - y);
    };
    for (size_t i = 0; i < view.items.size(); ++i) {
        const SceneViewItem& it = view.items[i];
        double d = 1e300, px, py;
        if (seen(it.at, px, py)) d = std::hypot(px - x, py - y) * 0.75;  // (its handle first, where an edge runs by)
        const std::vector<V3>& c = it.corners;
        if (c.size() == 4) {
            for (size_t k = 0; k < 4; ++k) d = std::min(d, segment(c[k], c[(k + 1) % 4]));
            // (and inside a card seen face on)
            double qx[4], qy[4];
            bool all = true;
            for (size_t k = 0; k < 4 && all; ++k) all = seen(c[k], qx[k], qy[k]);
            if (all) {
                int sign = 0;
                bool inside = true;
                for (size_t k = 0; k < 4 && inside; ++k) {
                    const double cr = (qx[(k + 1) % 4] - qx[k]) * (y - qy[k]) - (qy[(k + 1) % 4] - qy[k]) * (x - qx[k]);
                    const int s = cr > 0 ? 1 : cr < 0 ? -1 : 0;
                    if (s != 0 && sign != 0 && s != sign) inside = false;
                    if (s != 0) sign = s;
                }
                if (inside) d = std::min(d, reach * 0.9);
            }
        } else if (c.size() == 8) {
            for (int a = 0; a < 8; ++a)
                for (int bit = 1; bit < 8; bit <<= 1)
                    if (!(a & bit)) d = std::min(d, segment(c[size_t(a)], c[size_t(a | bit)]));
        }
        if (d < nearest) nearest = d, best = int(i);
    }
    return best;
}

bool sceneViewDragPoint(const ModelCamera& cam, double x, double y, const std::array<double, 3>& through, bool level,
                        std::array<double, 3>& out) {
    const V3 d = cam.ray(x, y);
    const V3 n = level ? V3{0, 1, 0} : V3{cam.R[6], cam.R[7], cam.R[8]};
    const double towards = dot(d, n);
    if (std::fabs(towards) < 1e-12) return false;
    const double s = dot(sub(through, cam.C), n) / towards;
    if (!(s > 0) || !std::isfinite(s)) return false;
    out = {cam.C[0] + d[0] * s, cam.C[1] + d[1] * s, cam.C[2] + d[2] * s};
    return true;
}

bool sceneViewMove(const Project& p, const Sequence& seq, FrameTime t, const SceneViewItem& item, const std::array<double, 3>& to,
                   std::vector<std::pair<std::string, double>>& values, std::string* why) {
    values.clear();
    const Clip* k = clipById(seq, item.clip);
    const Effect* e = k ? effectOf(*k, item.effect) : nullptr;
    if (!k || !e) {
        if (why) *why = "It is no longer in the sequence";
        return false;
    }
    if (!item.movable) {
        if (why) *why = "It stands where its file puts it, seen through the file's camera";
        return false;
    }
    (void)p;
    const FrameTime lt = std::clamp<FrameTime>(t - k->start, 0, std::max<FrameTime>(0, k->duration - 1));
    // (each value set so that, with its keys and expression, it reads `target` at lt)
    auto put = [&](const std::string& name, double target, double def) {
        values.emplace_back(name, keyedValue(*e, name, lt, def) + (target - e->p(name, lt, def)));
    };
    switch (item.kind) {
        case SceneViewItem::Kind::Light: {
            // Its place about what it lights: the direction round it, the height above it and the distance from it.
            const V3 v = sub(to, item.lightMid);
            const double d = length(v);
            if (!(d > 1e-9 * std::max(1.0, item.lightSize))) {
                if (why) *why = "A light cannot be where it lights";
                return false;
            }
            put("light_angle", std::atan2(v[0], v[2]) / kDeg, -40);
            put("light_height", std::asin(std::clamp(v[1] / d, -1.0, 1.0)) / kDeg, 45);
            put("light_distance", std::clamp(d / std::max(1e-12, item.lightSize), 0.1, 100.0), 3);
            return true;
        }
        case SceneViewItem::Kind::Title: {
            // Its Position X and Y, by how far one step of each moves its middle (least squares: they move it across
            // its own camera's view only).
            V3 mid;
            if (!titleMiddle(seq, *k, *e, lt, mid)) {
                if (why) *why = "The title has nothing to draw";
                return false;
            }
            const char* names[2] = {"pos_x", "pos_y"};
            V3 J[2];
            for (int a = 0; a < 2; ++a) {
                Effect moved = *e;
                moved.params[names[a]].set(lt, keyedValue(*e, names[a], lt, 0) + 1);
                V3 m2;
                if (!titleMiddle(seq, *k, moved, lt, m2)) return false;
                J[a] = sub(m2, mid);
            }
            const V3 want = sub(to, mid);
            const double a00 = dot(J[0], J[0]), a01 = dot(J[0], J[1]), a11 = dot(J[1], J[1]);
            const double b0 = dot(J[0], want), b1 = dot(J[1], want), det = a00 * a11 - a01 * a01;
            if (!(std::fabs(det) > 1e-18)) {
                if (why) *why = "The title does not move with its position here";
                return false;
            }
            put("pos_x", e->p("pos_x", lt, 0) + (b0 * a11 - b1 * a01) / det, 0);
            put("pos_y", e->p("pos_y", lt, 0) + (b1 * a00 - b0 * a01) / det, 0);
            return true;
        }
        default: {
            // A card's middle, a model's or splats' box and a Camera clip are where their Position puts them, plus
            // what does not move with it (a pivot turned, a box centred): Position moves them as far as it moves.
            const char* names[3] = {"pos_x", "pos_y", "pos_z"};
            for (int a = 0; a < 3; ++a) put(names[a], e->p(names[a], lt, 0) + (to[size_t(a)] - item.at[size_t(a)]), 0);
            return true;
        }
    }
}

}  // namespace montage
