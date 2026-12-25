#include "ClipAnalysis.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>

#include "Compositor.h"
#include "core/Automation.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/Surround.h"
#include "media/Decoder.h"
#include "media/DepthMap.h"
#include "media/Matting.h"
#include "media/MotionData.h"
#include "media/Reframe.h"
#include "media/Segmenter.h"
#include "media/VideoDepth.h"
#include "render/Processing.h"

namespace montage {

namespace {

// Media seconds shown at clip-local frame lt.
double sourceSeconds(const Sequence& s, const Clip& c, FrameTime lt) { return c.sourceFrameAt(c.start + lt) / s.fpsValue(); }

// The clip-local frame showing media time `sec` (nearest).
double localFrame(const Sequence& s, const Clip& c, double sec) { return c.localForSource(sec * s.fpsValue()); }

const MediaItem* videoMedia(const Project& p, const Clip& c, std::string* error) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m || m->kind != MediaKind::Video || !m->hasVideo || m->path.empty()) {
        if (error) *error = "Tracking needs a video clip";
        return nullptr;
    }
    return m;
}

}  // namespace

bool analyzeClipStabilization(const Project& p, const Sequence& s, const Clip& c, std::string& motion,
                              const TrackProgress& progress, const std::atomic<bool>* cancel, std::string* error, std::string* gyro,
                              std::string* gyroNote, const std::string* resume, const std::function<void(const std::string&)>& keep) {
    if (gyro) gyro->clear();
    if (gyroNote) gyroNote->clear();
    const MediaItem* m = videoMedia(p, c, error);
    if (!m) return false;
    const double a = sourceSeconds(s, c, 0), b = sourceSeconds(s, c, c.duration - 1);
    const double from = std::max(0.0, std::min(a, b) - 1.0);
    const double to = std::min(m->duration, std::max(a, b) + 1.0);
    CameraMotion before;
    const bool resumes = resume && cameraMotionFromString(*resume, before);
    std::function<void(const CameraMotion&)> kept;
    if (keep) kept = [&keep](const CameraMotion& so) { keep(cameraMotionToString(so)); };
    CameraMotion cm = analyzeCameraMotion(*m, from, to, progress, cancel, error, resumes ? &before : nullptr, kept);
    if (cm.steps.empty()) return false;
    motion = cameraMotionToString(cm);
    if (gyro && !m->projection.empty()) {
        if (gyroNote) *gyroNote = "360° footage: Camera Gyro works on flat pictures";
    } else if (gyro && hasMotionData(m->path)) {
        // The readings, lined up with the movement just measured.
        MotionData d;
        GyroSync sync;
        std::string why;
        if (readMotionData(m->path, d, &why) && syncMotionData(d, cm, sync, &why, 2.0, cancel)) {
            const double end = cm.start + double(cm.steps.size() - 1) / cm.fps;
            refineGyroLens(*m, d, sync, cm.fps, cm.start, end, nullptr, cancel);  // (else the tracker's measure stands)
            if (cancel && cancel->load()) return false;
            *gyro = gyroPathToString(gyroPath(d, sync, cm.fps, cm.start, end));
        } else if (cancel && cancel->load()) {
            return false;
        } else if (gyroNote) {
            *gyroNote = why;
        }
    } else if (gyro && gyroNote) {
        *gyroNote = "The clip has no camera motion data";
    }
    return true;
}

bool trackClipMask(const Project& p, const Sequence& s, const Clip& c, const Effect& e, FrameTime fromLocal, bool forward,
                   MotionModel model, std::vector<std::pair<FrameTime, TrackRegion>>& keys, const TrackProgress& progress,
                   const std::atomic<bool>* cancel, std::string* error) {
    keys.clear();
    const MediaItem* m = videoMedia(p, c, error);
    if (!m) return false;
    fromLocal = std::clamp<FrameTime>(fromLocal, 0, c.duration - 1);
    const FrameTime toLocal = forward ? c.duration - 1 : 0;
    if (fromLocal == toLocal) {
        if (error) *error = forward ? "Already at the clip's last frame" : "Already at the clip's first frame";
        return false;
    }
    TrackRegion start{e.p("mask.x", fromLocal, 0.5), e.p("mask.y", fromLocal, 0.5), e.p("mask.w", fromLocal, 0.4),
                      e.p("mask.h", fromLocal, 0.4), e.p("mask.rotation", fromLocal, 0)};
    const double fromSec = sourceSeconds(s, c, fromLocal), toSec = sourceSeconds(s, c, toLocal);
    const auto regions = trackRegion(*m, fromSec, toSec, start, model, progress, cancel, error);
    if (regions.size() < 2) {
        if (error && error->empty()) *error = "Nothing to track in the mask: draw it around something with detail";
        return false;
    }
    const double fps = m->fps.valid() ? m->fps.toDouble() : s.fpsValue();
    const double dir = toSec >= fromSec ? 1 : -1;
    for (size_t k = 0; k < regions.size(); ++k) {
        const FrameTime lt = FrameTime(std::llround(localFrame(s, c, fromSec + dir * double(k) / fps)));
        if (lt < 0 || lt >= c.duration) continue;
        if (!keys.empty() && keys.back().first == lt) keys.back().second = regions[k];  // several media frames per sequence frame
        else keys.push_back({lt, regions[k]});
    }
    return keys.size() >= 2;
}

void applyMaskTrack(Effect& e, const std::vector<std::pair<FrameTime, TrackRegion>>& keys) {
    if (keys.empty()) return;
    FrameTime lo = keys.front().first, hi = lo;
    for (const auto& [t, r] : keys) {
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    auto write = [&](const char* name, double TrackRegion::*field) {
        Param& prm = e.params[name];
        prm.keys.erase(std::remove_if(prm.keys.begin(), prm.keys.end(), [&](const Keyframe& k) { return k.t >= lo && k.t <= hi; }),
                       prm.keys.end());
        for (const auto& [t, r] : keys) prm.addKey(t, r.*field, Interp::Linear);
    };
    write("mask.x", &TrackRegion::x);
    write("mask.y", &TrackRegion::y);
    write("mask.w", &TrackRegion::w);
    write("mask.h", &TrackRegion::h);
    write("mask.rotation", &TrackRegion::rotation);
}

// ---- Corner pins -------------------------------------------------------------------

namespace {

const char* const kCornerParams[4][2] = {{"tl_x", "tl_y"}, {"tr_x", "tr_y"}, {"br_x", "br_y"}, {"bl_x", "bl_y"}};

bool hasPicture(const Project& p, const Clip& c) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    return c.enabled && m && m->kind == MediaKind::Video && m->hasVideo && !m->path.empty();
}

// Corners from one clip's frame into another's through the sequence frame at timeline frame t.
bool mapQuad(const Project& p, const Sequence& s, const Clip& from, const Clip& to, FrameTime t, TrackQuad& q) {
    if (from.id == to.id) return true;
    for (Point2& pt : q.p) {
        double x, y;
        if (!clipFrameToSequence(p, s, from, t, pt.x, pt.y, x, y) || !sequenceToClipFrame(p, s, to, t, x, y, pt.x, pt.y))
            return false;
    }
    return true;
}

}  // namespace

const Clip* footageBeneath(const Project& p, const Sequence& s, const Clip& c, FrameTime local) {
    const auto loc = edit::locate(s, c.id);
    const FrameTime t = c.start + local;
    if (loc && loc->track.kind == TrackKind::Video)
        for (int i = loc->track.index - 1; i >= 0; --i) {
            const Track& tr = s.videoTracks[size_t(i)];
            if (tr.muted) continue;
            const Clip* below = edit::clipAt(s, TrackRef{TrackKind::Video, i}, t);
            if (below && hasPicture(p, *below)) return below;
        }
    return nullptr;
}

const Clip* cornerTrackSource(const Project& p, const Sequence& s, const Clip& c, FrameTime local) {
    if (const Clip* below = footageBeneath(p, s, c, local)) return below;
    return hasPicture(p, c) ? &c : nullptr;
}

TrackQuad cornerPinQuad(const Effect& e, FrameTime t) {
    TrackQuad q;
    for (int k = 0; k < 4; ++k) q.p[k] = {e.p(kCornerParams[k][0], t, q.p[k].x), e.p(kCornerParams[k][1], t, q.p[k].y)};
    return q;
}

bool trackClipCorners(const Project& p, const Sequence& s, const Clip& c, const Effect& e, FrameTime fromLocal,
                      bool forward, std::vector<std::pair<FrameTime, TrackQuad>>& keys, const TrackProgress& progress,
                      const std::atomic<bool>* cancel, std::string* error) {
    keys.clear();
    fromLocal = std::clamp<FrameTime>(fromLocal, 0, c.duration - 1);
    // A Patch Fill's plane is on its own clip's footage.
    const bool patch = e.type == "patch_fill";
    const Clip* src = patch ? (hasPicture(p, c) ? &c : nullptr) : cornerTrackSource(p, s, c, fromLocal);
    if (!src) {
        if (error) *error = "Nothing to track: put the clip over video of the surface, or use a video clip";
        return false;
    }
    const MediaItem* m = p.findMedia(src->mediaId);
    // Timeline frames: from the playhead to the end (start) of whichever clip stops first.
    const FrameTime from = c.start + fromLocal;
    const FrameTime to = forward ? std::min(c.end(), src->end()) - 1 : std::max(c.start, src->start);
    if (from == to) {
        if (error) *error = forward ? "Already at the last frame to track" : "Already at the first frame to track";
        return false;
    }
    TrackQuad start = cornerPinQuad(e, fromLocal);
    if (patch && e.p("planar", fromLocal, 0) <= 0.5) start = patchPlaneStart(e, fromLocal);
    if (!mapQuad(p, s, c, *src, from, start)) {
        if (error) *error = "The clips have no picture to track";
        return false;
    }
    const double fromSec = sourceSeconds(s, *src, from - src->start), toSec = sourceSeconds(s, *src, to - src->start);
    const auto quads = trackQuad(*m, fromSec, toSec, start, progress, cancel, error);
    if (quads.size() < 2) {
        if (error && error->empty()) *error = "The surface was lost straight away";
        return false;
    }
    const double fps = m->fps.valid() ? m->fps.toDouble() : s.fpsValue();
    const double dir = toSec >= fromSec ? 1 : -1;
    for (size_t k = 0; k < quads.size(); ++k) {
        const FrameTime t = src->start + FrameTime(std::llround(localFrame(s, *src, fromSec + dir * double(k) / fps)));
        if (t < c.start || t >= c.end() || t < src->start || t >= src->end()) continue;
        TrackQuad q = quads[k];
        if (!mapQuad(p, s, *src, c, t, q)) continue;
        const FrameTime lt = t - c.start;
        if (!keys.empty() && keys.back().first == lt) keys.back().second = q;  // several media frames per sequence frame
        else keys.push_back({lt, q});
    }
    if (keys.size() < 2 && error) *error = "The surface was lost straight away";
    return keys.size() >= 2;
}

TrackQuad patchPlaneStart(const Effect& e, FrameTime t) {
    // Twice the mask's box each way (its corners turned with it), within the frame: the surface round the patch.
    const double cx = e.p("mask.x", t, 0.5), cy = e.p("mask.y", t, 0.5), w = e.p("mask.w", t, 0.4), h = e.p("mask.h", t, 0.4);
    const double a = e.p("mask.rotation", t, 0) * M_PI / 180, ca = std::cos(a), sa = std::sin(a);
    TrackQuad q;
    const double sx[4] = {-1, 1, 1, -1}, sy[4] = {-1, -1, 1, 1};
    for (int k = 0; k < 4; ++k) {
        const double dx = sx[k] * w, dy = sy[k] * h;
        q.p[k] = {std::clamp(cx + dx * ca - dy * sa, 0.0, 1.0), std::clamp(cy + dx * sa + dy * ca, 0.0, 1.0)};
    }
    return q;
}

void applyCornerTrack(Effect& e, const std::vector<std::pair<FrameTime, TrackQuad>>& keys) {
    if (keys.empty()) return;
    // A Patch Fill tracked for the first time follows its plane from the frame the track started on, where its mask is.
    if (e.type == "patch_fill" && e.p("planar", keys.front().first, 0) <= 0.5) {
        e.params["planar"] = Param(1.0);
        e.params["plane_ref"] = Param(double(keys.front().first));
    }
    FrameTime lo = keys.front().first, hi = lo;
    for (const auto& kv : keys) {
        lo = std::min(lo, kv.first);
        hi = std::max(hi, kv.first);
    }
    for (int k = 0; k < 4; ++k)
        for (int axis = 0; axis < 2; ++axis) {
            Param& prm = e.params[kCornerParams[k][axis]];
            prm.keys.erase(std::remove_if(prm.keys.begin(), prm.keys.end(), [&](const Keyframe& kf) { return kf.t >= lo && kf.t <= hi; }),
                           prm.keys.end());
            for (const auto& [t, q] : keys) prm.addKey(t, axis == 0 ? q.p[k].x : q.p[k].y, Interp::Linear);
        }
}

// ---- 3D camera tracking ---------------------------------------------------------------

bool solveClipCamera(const Project& p, const Sequence& s, const Clip& c, const CameraSolveOptions& options, CameraSolve& out,
                     const SolveProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    const MediaItem* m = videoMedia(p, c, error);
    if (!m) return false;
    const double a = sourceSeconds(s, c, 0), b = sourceSeconds(s, c, c.duration - 1);
    const double frame = 1 / (m->fps.valid() ? m->fps.toDouble() : s.fpsValue());
    const double from = std::max(0.0, std::min(a, b)), to = std::max(a, b) + frame;
    if (!solveMediaCamera(*m, from, to, options, out, progress, cancel, error)) return false;
    orientScene(out);
    return true;
}

CameraSolveOptions cameraTrackOptions(const Project& p, const Sequence& s, const Clip& c, const Effect& tracker) {
    CameraSolveOptions o;
    o.zoom = tracker.p("zoom", 0, 0) > 0.5;
    const int matteTrack = int(std::lround(tracker.p("matte_track", 0, 0))) - 1;  // (0: none)
    const bool matte = matteTrack >= 0 && matteTrack < int(s.videoTracks.size());
    // (a mask on at any frame: on now, or keyed)
    bool masked = false;
    for (const char* n : {"mask.shape", "mask.qualify", "mask.depth", "mask.volume"})
        if (const auto it = tracker.params.find(n); it != tracker.params.end()) masked = masked || it->second.varies() || it->second.value > 0.5;
    if (!matte && !masked) return o;
    const bool keepOnly = std::lround(tracker.p("solve_mask", 0, 0)) == 1;
    const bool luma = std::lround(tracker.p("matte_from", 0, 0)) == 1;
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    const std::string path = m ? m->path : std::string();
    // The pixels of the media's frame the sequence's frame is measured in (as the compositor scales masks' widths).
    const double mw = m && m->width > 0 ? m->width : s.width, mh = m && m->height > 0 ? m->height : s.height;
    const int fit = int(std::lround(c.motion.p("fit", 0, 0)));
    const double fitX = fit == 0 ? std::min(s.width / mw, s.height / mh) : fit == 1 ? std::max(s.width / mw, s.height / mh)
                        : fit == 2 ? s.width / mw : 1.0;
    o.leaveOut = [&p, &s, &c, e = tracker, masked, matte, matteTrack, keepOnly, luma, path, mw, fitX](
                     int, double seconds, const Frame16& picture, std::vector<float>& map) {
        const int W = picture.width, H = picture.height;
        if (W <= 0 || H <= 0 || c.duration <= 0) return;
        const FrameTime lt = std::clamp<FrameTime>(FrameTime(std::llround(localFrame(s, c, seconds))), 0, c.duration - 1);
        const size_t n = size_t(W) * size_t(H);
        std::vector<float> cover;
        bool any = false;
        if (masked && hasMask(e, lt)) {
            // The mask as the compositor draws it on the clip's picture, with what the frame holds for it.
            const Image img = toImage(picture);
            std::shared_ptr<const ValueMap> people;
            if (needsPersonMatte(e, lt) && mattingAvailable() && mattingModel().installed()) people = cachedPersonMatte(img);
            const PersonScope personScope(people);
            std::shared_ptr<const DepthMap> depth;
            if (needsDepth(e, lt)) {
                depth = analysedDepth(path, seconds);
                if (!depth && depthAvailable() && depthModel().installed()) depth = cachedDepth(img);
            }
            const DepthScope depthScope(depth);
            const CryptomatteScope cryptoScope(needsCryptomatte(e, lt) ? path : std::string());
            cover = effectMatte(e, lt, img, W / std::max(1.0, mw * fitX), seconds);
            any = cover.size() == n;
        }
        if (cover.size() != n) cover.assign(n, 0.f);
        if (matte) {
            // The matte track alone, each pixel of the analysed picture taken to where the clip's transform puts it.
            const FrameTime t = c.start + lt;
            RenderOptions ro;
            ro.scale = std::min(1.0, 1280.0 / std::max(1, s.width));
            ro.soloVideoTrack = matteTrack;
            const Image mi = renderSequenceFrame(p, s, t, ro);
            if (!mi.empty()) {
                any = true;
                constexpr int step = 8;
                const int gw = W / step + 2, gh = H / step + 2;
                std::vector<double> gx(size_t(gw) * size_t(gh)), gy(gx.size());
                std::vector<char> gok(gx.size());
                for (int j = 0; j < gh; ++j)
                    for (int i = 0; i < gw; ++i) {
                        double x = 0, y = 0;
                        const size_t k = size_t(j) * size_t(gw) + size_t(i);
                        gok[k] = clipFrameToSequence(p, s, c, t, double(i * step + 0.5) / W, double(j * step + 0.5) / H, x, y);
                        gx[k] = x * ro.scale;
                        gy[k] = y * ro.scale;
                    }
                for (int y = 0; y < H; ++y)
                    for (int x = 0; x < W; ++x) {
                        const int i = x / step, j = y / step;
                        const double fx = double(x % step) / step, fy = double(y % step) / step;
                        const size_t k00 = size_t(j) * size_t(gw) + size_t(i), k10 = k00 + 1, k01 = k00 + size_t(gw), k11 = k01 + 1;
                        if (!gok[k00] || !gok[k10] || !gok[k01] || !gok[k11]) continue;
                        auto lerp = [&](const std::vector<double>& g) {
                            return (g[k00] * (1 - fx) + g[k10] * fx) * (1 - fy) + (g[k01] * (1 - fx) + g[k11] * fx) * fy;
                        };
                        const int sx = int(std::floor(lerp(gx))), sy = int(std::floor(lerp(gy)));
                        if (sx < 0 || sy < 0 || sx >= mi.width || sy >= mi.height) continue;
                        const float* q = &mi.px[(size_t(sy) * size_t(mi.width) + size_t(sx)) * 4];
                        const float v = luma ? 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2] : q[3];
                        float& d = cover[size_t(y) * size_t(W) + size_t(x)];
                        d = std::max(d, std::clamp(v, 0.f, 1.f));
                    }
            }
        }
        if (!any) return;
        map = std::move(cover);
        if (keepOnly)
            for (float& v : map) v = 1 - v;
    };
    return o;
}

bool clipCameraSolve(const Clip& c, CameraSolve& out, Id* effect) {
    for (const Effect& e : c.effects)
        if (e.type == "camera_track" && cameraSolveFromString(e.s("solve"), out)) {
            if (effect) *effect = e.id;
            return true;
        }
    return false;
}

int cameraSolveFrame(const Sequence& s, const Clip& c, const CameraSolve& solve, FrameTime local) {
    if (!(solve.fps > 0) || local < 0 || local >= c.duration) return -1;
    const long long i = std::llround((sourceSeconds(s, c, local) - solve.start) * solve.fps);
    return i >= 0 && i < (long long)solve.cameras.size() ? int(i) : -1;
}

bool sceneRectangleAt(const Sequence& s, const Clip& c, const CameraSolve& solve, FrameTime local, double x, double y, double size,
                      double aspect, bool upright, double turn, std::array<Vec3, 4>& out, std::string* error) {
    const int frame = cameraSolveFrame(s, c, solve, local);
    if (frame < 0 || !solve.cameras[size_t(frame)].valid) {
        if (error) *error = "The camera is not solved at this frame";
        return false;
    }
    if (!solve.oriented) {
        if (error) *error = "No ground was found in the shot to place things on";
        return false;
    }
    Vec3 at;
    if (!groundPoint(solve, frame, {x * solve.width, y * solve.height}, at)) {
        if (error) *error = "That point is not on the ground: pick one below the horizon";
        return false;
    }
    const Vec3 C = solve.cameras[size_t(frame)].C;
    const double distance = std::sqrt((at.x - C.x) * (at.x - C.x) + (at.y - C.y) * (at.y - C.y) + (at.z - C.z) * (at.z - C.z));
    const double w = std::max(1e-6, size) * distance, h = w * aspect;
    if (upright) at.y += h / 2;
    out = sceneRectangle(solve, at, w, h, upright, turn);
    return true;
}

bool sceneCornerKeys(const Project& p, const Sequence& s, const Clip& footage, const CameraSolve& solve,
                     const std::array<Vec3, 4>& corners, const Clip& over, std::vector<std::pair<FrameTime, TrackQuad>>& keys,
                     std::string* error) {
    keys.clear();
    const FrameTime from = std::max(footage.start, over.start), to = std::min(footage.end(), over.end());
    for (FrameTime t = from; t < to; ++t) {
        const int frame = cameraSolveFrame(s, footage, solve, t - footage.start);
        if (frame < 0) continue;
        TrackQuad q;
        bool ok = true;
        for (int k = 0; k < 4 && ok; ++k) {
            Point2 px;
            ok = solve.project(frame, corners[size_t(k)], px);
            q.p[k] = {px.x / solve.width, px.y / solve.height};
        }
        if (ok && mapQuad(p, s, footage, over, t, q)) keys.push_back({t - over.start, q});
    }
    if (keys.empty() && error) *error = "The rectangle is not in view where the camera is solved";
    return !keys.empty();
}

Id placeSceneTitle(Project& p, Sequence& s, Id footageId, const std::string& text, const std::array<Vec3, 4>& corners,
                   std::string* error) {
    auto fail = [&](const char* message) {
        if (error) *error = message;
        return Id(0);
    };
    const auto loc = edit::locate(s, footageId);
    const Clip* found = edit::clipById(s, footageId);
    if (!loc || !found || loc->track.kind != TrackKind::Video) return fail("Place titles over a video clip");
    const Clip footage = *found;
    CameraSolve solve;
    if (!clipCameraSolve(footage, solve)) return fail("Solve the clip's camera first (3D Camera Tracker)");
    Clip title = makeGeneratorClip(p, "title", footage.duration);
    title.generator.strings["text"] = text;
    title.name = text.substr(0, 40);
    title.start = footage.start;
    std::vector<std::pair<FrameTime, TrackQuad>> keys;
    if (!sceneCornerKeys(p, s, footage, solve, corners, title, keys, error)) return 0;
    Effect pin = makeEffect(p, "corner_pin");
    applyCornerTrack(pin, keys);
    title.effects.push_back(pin);
    // The first track above the footage with room for it, else a new one.
    TrackRef track{TrackKind::Video, -1};
    for (int i = loc->track.index + 1; i < int(s.videoTracks.size()) && track.index < 0; ++i) {
        bool room = true;
        for (const Clip& c : s.videoTracks[size_t(i)].clips) room = room && (c.end() <= footage.start || c.start >= footage.end());
        if (room) track.index = i;
    }
    if (track.index < 0) track = edit::addTrack(p, s, TrackKind::Video);
    const auto r = edit::overwrite(p, s, track, title);
    if (!r.ok || r.created.empty()) {
        if (error) *error = r.error.empty() ? "The title could not be placed" : r.error;
        return 0;
    }
    return r.created[0];
}

// ---- Following -----------------------------------------------------------------------

bool trackClipFollow(const Project& p, const Sequence& s, const Clip& c, FrameTime fromLocal, bool forward,
                     MotionModel model, double size, std::vector<FollowKey>& keys, const TrackProgress& progress,
                     const std::atomic<bool>* cancel, std::string* error) {
    keys.clear();
    fromLocal = std::clamp<FrameTime>(fromLocal, 0, c.duration - 1);
    const Clip* src = footageBeneath(p, s, c, fromLocal);
    if (!src) {
        if (error) *error = "Nothing to follow: put this clip on a track above video";
        return false;
    }
    const MediaItem* m = p.findMedia(src->mediaId);
    const FrameTime from = c.start + fromLocal;
    const FrameTime to = forward ? std::min(c.end(), src->end()) - 1 : std::max(c.start, src->start);
    if (from == to) {
        if (error) *error = forward ? "Already at the last frame to track" : "Already at the first frame to track";
        return false;
    }
    // Where the clip's anchor point lands on screen, and a square around it, in the footage's frame.
    const double x0 = c.motion.p("pos_x", fromLocal), y0 = c.motion.p("pos_y", fromLocal);
    const double scale0 = c.motion.p("scale", fromLocal, 100), rot0 = c.motion.p("rotation", fromLocal);
    const double cx = s.width / 2.0 + x0, cy = s.height / 2.0 + y0, half = std::clamp(size, 0.02, 1.0) * s.height / 2;
    double u, v, ux, vx, uy, vy;
    if (!sequenceToClipFrame(p, s, *src, from, cx, cy, u, v) || !sequenceToClipFrame(p, s, *src, from, cx + half, cy, ux, vx) ||
        !sequenceToClipFrame(p, s, *src, from, cx, cy + half, uy, vy)) {
        if (error) *error = "The footage beneath has no picture there";
        return false;
    }
    const TrackRegion start{u, v, 2 * std::hypot(ux - u, vx - v), 2 * std::hypot(uy - u, vy - v), 0};
    const double fromSec = sourceSeconds(s, *src, from - src->start), toSec = sourceSeconds(s, *src, to - src->start);
    const auto regions = trackRegion(*m, fromSec, toSec, start, model, progress, cancel, error);
    if (regions.size() < 2) {
        if (error && error->empty()) *error = "Lost straight away: put the clip's position on something with detail";
        return false;
    }
    const double fps = m->fps.valid() ? m->fps.toDouble() : s.fpsValue();
    const double dir = toSec >= fromSec ? 1 : -1;
    for (size_t k = 0; k < regions.size(); ++k) {
        const FrameTime t = src->start + FrameTime(std::llround(localFrame(s, *src, fromSec + dir * double(k) / fps)));
        if (t < c.start || t >= c.end() || t < src->start || t >= src->end()) continue;
        double x, y;
        if (!clipFrameToSequence(p, s, *src, t, regions[k].x, regions[k].y, x, y)) continue;
        FollowKey key{t - c.start, x - s.width / 2.0, y - s.height / 2.0, scale0 * regions[k].w / std::max(1e-9, start.w),
                      rot0 + regions[k].rotation - start.rotation};
        if (!keys.empty() && keys.back().t == key.t) keys.back() = key;  // several media frames per sequence frame
        else keys.push_back(key);
    }
    if (keys.size() < 2 && error) *error = "Lost straight away: put the clip's position on something with detail";
    return keys.size() >= 2;
}

void applyFollow(Clip& c, const std::vector<FollowKey>& keys, MotionModel model) {
    if (keys.empty()) return;
    FrameTime lo = keys.front().t, hi = lo;
    for (const FollowKey& k : keys) {
        lo = std::min(lo, k.t);
        hi = std::max(hi, k.t);
    }
    auto write = [&](const char* name, double FollowKey::*field) {
        Param& prm = c.motion.params[name];
        prm.keys.erase(std::remove_if(prm.keys.begin(), prm.keys.end(), [&](const Keyframe& k) { return k.t >= lo && k.t <= hi; }),
                       prm.keys.end());
        for (const FollowKey& k : keys) prm.addKey(k.t, k.*field, Interp::Linear);
    };
    write("pos_x", &FollowKey::x);
    write("pos_y", &FollowKey::y);
    if (model != MotionModel::Translation) write("scale", &FollowKey::scale);
    if (model == MotionModel::Similarity) write("rotation", &FollowKey::rotation);
}

// ---- Panning that follows the picture ------------------------------------------------

const Clip* panFollowSource(const Project& p, const Sequence& s, const Clip& a, FrameTime t, double x, double y) {
    if (x >= 0 && y >= 0) {
        // What is seen at the point: the topmost clip from a file whose frame covers it.
        for (int i = int(s.videoTracks.size()) - 1; i >= 0; --i) {
            if (s.videoTracks[size_t(i)].muted) continue;
            const Clip* c = edit::clipAt(s, TrackRef{TrackKind::Video, i}, t);
            const MediaItem* m = c && c->enabled && c->mediaId ? p.findMedia(c->mediaId) : nullptr;
            if (!m) continue;  // empty, off, or a generator (a title over the picture)
            double u, v;
            if (!sequenceToClipFrame(p, s, *c, t, x * s.width, y * s.height, u, v) || u < 0 || u > 1 || v < 0 || v > 1) continue;
            return hasPicture(p, *c) ? c : nullptr;
        }
        return nullptr;
    }
    for (Id id : edit::linkedClips(s, a.id)) {
        const auto loc = edit::locate(s, id);
        const Clip* c = edit::clipById(s, id);
        if (loc && loc->track.kind == TrackKind::Video && !trackAt(s, loc->track)->muted && c && t >= c->start &&
            t < c->end() && hasPicture(p, *c))
            return c;
    }
    for (int i = int(s.videoTracks.size()) - 1; i >= 0; --i) {
        if (s.videoTracks[size_t(i)].muted) continue;
        const Clip* c = edit::clipAt(s, TrackRef{TrackKind::Video, i}, t);
        if (c && hasPicture(p, *c)) return c;
    }
    return nullptr;
}

bool panFollowSubject(const Project& p, const Sequence& s, const Clip& a, FrameTime t, double& x, double& y,
                      std::string* error) {
    const Clip* src = panFollowSource(p, s, a, t);
    if (!src) {
        if (error) *error = "No picture to follow here: the sound needs video on screen with it";
        return false;
    }
    const MediaItem* m = p.findMedia(src->mediaId);
    const double fps = m->fps.valid() ? m->fps.toDouble() : s.fpsValue();
    const double sec = sourceSeconds(s, *src, t - src->start);
    // The frame before too, for what moves.
    const auto pts = findSubject(m->path, std::max(0.0, sec - 1 / fps), sec, 1 / fps, {}, nullptr, error);
    if (pts.empty()) return false;
    double X, Y;
    if (!clipFrameToSequence(p, s, *src, t, pts.back().x, pts.back().y, X, Y)) {
        if (error) *error = "The picture has nothing there to follow";
        return false;
    }
    x = std::clamp(X / s.width, 0.0, 1.0);
    y = std::clamp(Y / s.height, 0.0, 1.0);
    return true;
}

bool trackPanFollow(const Project& p, const Sequence& s, const Clip& a, FrameTime from, double x, double y, double size,
                    std::vector<PanFollowKey>& keys, const TrackProgress& progress, const std::atomic<bool>* cancel,
                    std::string* error, Id* source) {
    keys.clear();
    if (a.duration <= 0) return false;
    from = std::clamp<FrameTime>(from, a.start, a.end() - 1);
    x = std::clamp(x, 0.0, 1.0);
    y = std::clamp(y, 0.0, 1.0);
    const Clip* src = panFollowSource(p, s, a, from, x, y);
    if (!src) {
        if (error)
            *error = panFollowSource(p, s, a, from) ? "Nothing that moves is seen there: pick a point on the video"
                                                    : "No picture to follow here: the sound needs video on screen with it";
        return false;
    }
    if (source) *source = src->id;
    const MediaItem* m = p.findMedia(src->mediaId);
    // The square around the point, in the footage's own frame.
    const double cx = x * s.width, cy = y * s.height;
    const double half = std::clamp(size, 0.02, 1.0) * s.height / 2;
    double u, v, ux, vx, uy, vy;
    if (!sequenceToClipFrame(p, s, *src, from, cx, cy, u, v) || !sequenceToClipFrame(p, s, *src, from, cx + half, cy, ux, vx) ||
        !sequenceToClipFrame(p, s, *src, from, cx, cy + half, uy, vy)) {
        if (error) *error = "The picture has nothing there to follow";
        return false;
    }
    const TrackRegion start{u, v, 2 * std::hypot(ux - u, vx - v), 2 * std::hypot(uy - u, vy - v), 0};
    const FrameTime lo = std::max(a.start, src->start), hi = std::min(a.end(), src->end()) - 1;
    const double fps = m->fps.valid() ? m->fps.toDouble() : s.fpsValue();
    const double span = double(std::max<FrameTime>(1, hi - lo));
    std::string why;  // what the tracker said, if it found nothing
    // One direction from `from` to timeline frame `to`, as keys in tracking order.
    auto run = [&](FrameTime to, double offset, double share, std::vector<PanFollowKey>& out) -> bool {
        if (to == from) return true;
        const double fromSec = sourceSeconds(s, *src, from - src->start), toSec = sourceSeconds(s, *src, to - src->start);
        TrackProgress part;
        if (progress) part = [&](double f) { progress(offset + f * share); };
        std::string said;
        const auto regions = trackRegion(*m, fromSec, toSec, start, MotionModel::Translation, part, cancel, &said);
        if (cancel && cancel->load()) {
            if (error) *error = said.empty() ? "Stopped" : said;
            return false;
        }
        if (regions.empty() && why.empty()) why = said;
        const double dir = toSec >= fromSec ? 1 : -1;
        for (size_t k = 0; k < regions.size(); ++k) {
            const FrameTime t = src->start + FrameTime(std::llround(localFrame(s, *src, fromSec + dir * double(k) / fps)));
            if (t < lo || t > hi) continue;
            double X, Y;
            if (!clipFrameToSequence(p, s, *src, t, regions[k].x, regions[k].y, X, Y)) continue;
            const PanFollowKey key{t, X / s.width, Y / s.height};
            if (!out.empty() && out.back().t == t) out.back() = key;  // several media frames per sequence frame
            else out.push_back(key);
        }
        return true;
    };
    std::vector<PanFollowKey> ahead, behind;
    if (!run(hi, 0, double(hi - from) / span, ahead) || !run(lo, double(hi - from) / span, double(from - lo) / span, behind))
        return false;
    // Backwards from `from`, then forwards from it (the first key of each being `from` itself).
    for (auto it = behind.rbegin(); it != behind.rend(); ++it) keys.push_back(*it);
    for (const PanFollowKey& k : ahead)
        if (keys.empty() || k.t > keys.back().t) keys.push_back(k);
    if (keys.size() < 2 && error) *error = !why.empty() ? why : "Lost straight away: pick something with detail to follow";
    return keys.size() >= 2;
}

bool panFollowStereo(const Sequence& s, const Track& t) {
    if (layoutChannels(s.audioLayout) <= 2) return true;
    return t.output && std::any_of(s.buses.begin(), s.buses.end(), [&](const Bus& b) { return b.id == t.output; });
}

void panFollowPosition(const Sequence& s, double x, double width, bool stereo, double& panX, double& panY) {
    x = std::clamp(x, 0.0, 1.0);
    width = std::clamp(width, 0.0, 1.0);
    if (s.spherical) {
        // Longitude across the picture, straight ahead in the middle.
        const double azimuth = (x - 0.5) * (s.vr180 ? 180.0 : 360.0) * M_PI / 180;
        panX = std::sin(azimuth);
        panY = std::cos(azimuth);
        return;
    }
    if (stereo) {
        panX = (2 * x - 1) * width;
        panY = 1;
        return;
    }
    // A flat picture seen as through a window in front: its edges at ±30° (in perspective across it).
    const double angle = std::atan((2 * x - 1) * width * std::tan(30 * M_PI / 180));
    panX = std::sin(angle);
    panY = std::cos(angle);
}

bool applyPanFollow(const Sequence& s, Track& t, const std::vector<PanFollowKey>& keys, double width) {
    if (keys.size() < 2 || t.kind != TrackKind::Audio) return false;
    const bool stereo = panFollowStereo(s, t);
    const bool reading = automationReads(trackAutomation(t));
    const Track was = t;
    // A pixel or two of tracking jitter would be heard as the sound wobbling: a five-frame moving average.
    std::vector<double> xs(keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        double sum = 0;
        int n = 0;
        for (size_t j = i >= 2 ? i - 2 : 0; j <= std::min(keys.size() - 1, i + 2); ++j, ++n) sum += keys[j].x;
        xs[i] = sum / n;
    }
    const FrameTime lo = keys.front().t, hi = keys.back().t;
    // value(i): the lane's value at key i.
    auto write = [&](Param& lane, double still, const std::function<double(size_t)>& value) {
        if (!reading) lane.keys.clear();  // not heard: what was heard is the fader as set
        const double before = lane.animated() ? lane.at(lo - 1) : still, after = lane.animated() ? lane.at(hi + 1) : still;
        const bool keyBefore = lane.keyAt(lo - 1) != nullptr, keyAfter = lane.keyAt(hi + 1) != nullptr;
        std::erase_if(lane.keys, [&](const Keyframe& k) { return k.t >= lo && k.t <= hi; });
        std::vector<Keyframe> path;
        for (size_t i = 0; i < keys.size(); ++i) path.push_back({keys[i].t, value(i)});
        thinKeys(path, 0.005);
        for (const Keyframe& k : path) lane.addKey(k.t, k.v, Interp::Linear);
        // Outside the span the lane stays what it was (a lane with no keys before plays its static value there).
        if (lo > 0 && !keyBefore) lane.addKey(lo - 1, before, Interp::Linear);
        if (!keyAfter) lane.addKey(hi + 1, after, Interp::Linear);
    };
    if (stereo) {
        write(t.panAuto, t.pan, [&](size_t i) {
            double px, py;
            panFollowPosition(s, xs[i], width, true, px, py);
            return px;
        });
    } else {
        // The direction followed, at the distance the track was heard at (all the way out if it was in the middle).
        std::vector<double> px(keys.size()), py(keys.size());
        for (size_t i = 0; i < keys.size(); ++i) {
            const SurroundPan heard = trackSurroundAt(was, double(keys[i].t));
            double d = std::min(1.0, std::hypot(heard.x, heard.y));
            if (d < 0.1) d = 1;
            panFollowPosition(s, xs[i], width, false, px[i], py[i]);
            px[i] *= d;
            py[i] *= d;
        }
        write(t.surroundXAuto, t.surround.x, [&](size_t i) { return px[i]; });
        write(t.surroundYAuto, t.surround.y, [&](size_t i) { return py[i]; });
        if (!reading) t.surroundZAuto.keys.clear();
    }
    if (!reading) t.automation = int(AutomationMode::Read);
    return true;
}

// ---- Auto Reframe -----------------------------------------------------------------

bool analyzeClipReframe(const Project& p, const Sequence& s, const Clip& c, int speed, std::vector<ReframeKey>& path,
                        const TrackProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    path.clear();
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image) || m->path.empty()) {
        if (error) *error = "Auto Reframe needs a video or still clip";
        return false;
    }
    if (m->kind == MediaKind::Image) {
        const auto pts = findSubject(m->path, 0, 0, 1, progress, cancel, error);
        if (pts.empty()) return false;
        path.push_back({0, pts[0].x, pts[0].y});
        return true;
    }
    const double a = sourceSeconds(s, c, 0), b = sourceSeconds(s, c, c.duration - 1);
    // Five samples a second of the clip as it plays (ten when following fast action).
    const double every = speed >= 2 ? 0.1 : 0.2;
    const double step = std::max(0.02, every * std::fabs(b - a) / std::max(1e-6, double(c.duration - 1) / s.fpsValue()));
    const auto pts = findSubject(m->path, a, b, c.duration > 1 ? step : 1, progress, cancel, error);
    if (pts.empty()) return false;
    static const double smooth[3] = {1.6, 0.8, 0.35};  // seconds
    const auto sm = smoothSubjectPath(pts, smooth[std::clamp(speed, 0, 2)] * std::max(0.05, std::fabs(b - a)) /
                                               std::max(1e-6, double(std::max<FrameTime>(1, c.duration - 1)) / s.fpsValue()));
    for (const SubjectPoint& q : sm) {
        const FrameTime t = FrameTime(std::llround(localFrame(s, c, q.t)));
        if (t < 0 || t >= c.duration) continue;
        if (!path.empty() && path.back().t == t) continue;
        path.push_back({t, q.x, q.y});
    }
    std::sort(path.begin(), path.end(), [](const ReframeKey& l, const ReframeKey& r) { return l.t < r.t; });
    return !path.empty();
}

void applyReframe(const Project& p, const Sequence& s, Clip& c, const std::vector<ReframeKey>& path) {
    if (path.empty()) return;
    double mw = 0, mh = 0;
    if (!clipFrameSize(p, s, c, mw, mh) || mw <= 0 || mh <= 0) return;
    c.motion.params["fit"] = Param(1.0);  // fill the frame
    const double scale = c.motion.p("scale", 0, 100) / 100.0;
    const double fill = std::max(s.width / mw, s.height / mh) * scale;
    const double dw = mw * fill * std::fabs(c.motion.p("scale_x", 0, 100) / 100.0);
    const double dh = mh * fill * std::fabs(c.motion.p("scale_y", 0, 100) / 100.0);
    const double slackX = std::max(0.0, (dw - s.width) / 2), slackY = std::max(0.0, (dh - s.height) / 2);
    Param px, py;
    bool moves = false;
    for (const ReframeKey& k : path) {
        const double x = std::clamp(-(k.x - 0.5) * dw, -slackX, slackX), y = std::clamp(-(k.y - 0.5) * dh, -slackY, slackY);
        px.addKey(k.t, x, Interp::Linear);
        py.addKey(k.t, y, Interp::Linear);
        moves = moves || std::fabs(x - px.keys.front().v) > 0.5 || std::fabs(y - py.keys.front().v) > 0.5;
    }
    // A subject that stays put gives a still frame, not a row of identical keys.
    c.motion.params["pos_x"] = moves ? px : Param(px.keys.front().v);
    c.motion.params["pos_y"] = moves ? py : Param(py.keys.front().v);
}

bool analyzeSequenceReframe(const Project& p, const Sequence& s, int speed, std::map<Id, std::vector<ReframeKey>>& paths,
                            const TrackProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    paths.clear();
    std::vector<const Clip*> clips;
    for (const Track& t : s.videoTracks)
        for (const Clip& c : t.clips) {
            const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
            if (m && (m->kind == MediaKind::Video || m->kind == MediaKind::Image) && !m->path.empty()) clips.push_back(&c);
        }
    for (size_t i = 0; i < clips.size(); ++i) {
        if (cancel && cancel->load()) return false;
        std::vector<ReframeKey> path;
        std::string err;
        const auto part = [&](double f) {
            if (progress) progress((double(i) + f) / double(clips.size()));
        };
        if (analyzeClipReframe(p, s, *clips[i], speed, path, part, cancel, &err)) paths[clips[i]->id] = std::move(path);
        else if (error && error->empty()) *error = err;  // kept for the caller; other clips still go ahead
    }
    return !(cancel && cancel->load());
}

void reframeSize(const Sequence& s, int aspectW, int aspectH, int& width, int& height) {
    const int shortSide = std::min(s.width, s.height);
    auto even = [](double v) { return std::max(2, int(std::lround(v / 2)) * 2); };
    if (aspectW >= aspectH) {
        height = even(shortSide);
        width = even(double(shortSide) * aspectW / std::max(1, aspectH));
    } else {
        width = even(shortSide);
        height = even(double(shortSide) * aspectH / std::max(1, aspectW));
    }
}

Id makeReframedSequence(Project& p, Id seq, int width, int height, const std::map<Id, std::vector<ReframeKey>>& paths,
                        const std::string& name) {
    const Sequence* src = p.findSequence(seq);
    if (!src) return 0;
    const int g = std::gcd(width, height);
    const std::string label = name.empty() ? src->name + " " + std::to_string(width / std::max(1, g)) + ":" +
                                                 std::to_string(height / std::max(1, g))
                                           : name;
    std::map<Id, Id> ids;
    const Id out = edit::duplicateSequence(p, seq, label, &ids);
    Sequence* s = p.findSequence(out);
    s->width = width;
    s->height = height;
    for (MediaItem& m : p.media)
        if (m.kind == MediaKind::Sequence && m.sequenceId == out) {
            m.width = width;
            m.height = height;
        }
    for (const auto& [oldId, path] : paths) {
        auto it = ids.find(oldId);
        if (it == ids.end()) continue;
        if (Clip* c = edit::clipById(*s, it->second)) applyReframe(p, *s, *c, path);
    }
    return out;
}

// ---- Object masks ---------------------------------------------------------------

namespace {

double mediaFps(const Sequence& s, const MediaItem& m) { return m.fps.valid() ? m.fps.toDouble() : s.fpsValue(); }

ObjectMask objectFor(const Sequence& s, const MediaItem& m, const ObjectMask* existing) {
    ObjectMask o = existing ? *existing : ObjectMask{};
    if (o.fps <= 0) o.fps = mediaFps(s, m);
    for (ObjectMask& x : o.more) x.fps = o.fps;
    return o;
}

// Object `which` of `o`, added (empty) when `which` is its count.
ObjectMask& objectIn(ObjectMask& o, int which) {
    if (which >= o.count()) {
        ObjectMask x;
        x.fps = o.fps;
        o.more.push_back(std::move(x));
        return o.more.back();
    }
    return o.object(which);
}

// The media frame range a clip shows (inclusive, ascending).
void clipFrameRange(const Sequence& s, const Clip& c, const ObjectMask& o, const MediaItem& m, int64_t& lo, int64_t& hi) {
    const int64_t a = o.frameAt(sourceSeconds(s, c, 0)), b = o.frameAt(sourceSeconds(s, c, c.duration - 1));
    lo = std::max<int64_t>(0, std::min(a, b));
    hi = std::max(a, b);
    if (m.duration > 0) hi = std::min<int64_t>(hi, std::max<int64_t>(0, int64_t(std::ceil(m.duration * o.fps)) - 1));
}

// Decodes media frame n at the model's input size.
Frame16Ptr modelFrame(VideoDecoder& dec, const MediaItem& m, const ObjectMask& o, int64_t n) {
    const FramesOf media(m);
    return dec.frameAt(media.lead != 0 ? media.frame(double(n), o.fps) : (double(n) + 0.5) / o.fps, kSegmenterInput, kSegmenterInput, true);
}

}  // namespace

int64_t clipObjectFrame(const Project& p, const Sequence& s, const Clip& c, FrameTime local) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m) return 0;
    ObjectMask o;
    o.fps = mediaFps(s, *m);
    return o.frameAt(sourceSeconds(s, c, local));
}

std::shared_ptr<ObjectMask> withObjectPoint(const Project& p, const Sequence& s, const Clip& c, const Effect& e,
                                            FrameTime local, const ObjectPoint& point, int which) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m) return nullptr;
    auto o = std::make_shared<ObjectMask>(objectFor(s, *m, e.object.get()));
    objectIn(*o, which).prompts[o->frameAt(sourceSeconds(s, c, local))].push_back(point);
    return o;
}

std::shared_ptr<ObjectMask> withObjectPrompts(const Project& p, const Sequence& s, const Clip& c, const Effect& e,
                                              FrameTime local, const std::vector<ObjectPoint>& points, int which) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m) return nullptr;
    auto o = std::make_shared<ObjectMask>(objectFor(s, *m, e.object.get()));
    const int64_t n = o->frameAt(sourceSeconds(s, c, local));
    ObjectMask& t = objectIn(*o, which);
    if (points.empty()) {
        t.prompts.erase(n);
        t.frames.erase(n);
    } else {
        t.prompts[n] = points;
    }
    return o;
}

std::shared_ptr<ObjectMask> withNewObject(const Project& p, const Sequence& s, const Clip& c, const Effect& e, bool subtract,
                                          int* which) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m) return nullptr;
    if (!e.object && subtract) return nullptr;  // (nothing to cut out of yet)
    auto o = std::make_shared<ObjectMask>(objectFor(s, *m, e.object.get()));
    const int index = e.object ? o->count() : 0;  // (a mask with no object yet: this is its first)
    objectIn(*o, index).subtract = subtract;
    if (which) *which = index;
    return o;
}

std::shared_ptr<ObjectMask> withoutObject(const Effect& e, int which) {
    if (!e.object || which < 0 || which >= e.object->count()) return e.object ? std::make_shared<ObjectMask>(*e.object) : nullptr;
    auto o = std::make_shared<ObjectMask>(*e.object);
    if (which > 0) {
        o->more.erase(o->more.begin() + (which - 1));
        return o;
    }
    if (o->more.empty()) return nullptr;
    // The next object that adds becomes the first; a cut-out stays a cut-out, under an empty first object if need be.
    std::vector<ObjectMask> rest = std::move(o->more);
    auto adds = std::find_if(rest.begin(), rest.end(), [](const ObjectMask& x) { return !x.subtract; });
    if (adds == rest.end() && o->prompts.empty() && o->frames.empty()) return nullptr;  // (an empty first removed: all goes)
    ObjectMask first;
    if (adds != rest.end()) {
        first = std::move(*adds);
        rest.erase(adds);
    }
    first.more = std::move(rest);
    first.subtract = false;
    first.fps = o->fps;
    return std::make_shared<ObjectMask>(std::move(first));
}

std::shared_ptr<ObjectMask> withObjectSubtracted(const Effect& e, int which, bool subtract) {
    if (!e.object) return nullptr;
    auto o = std::make_shared<ObjectMask>(*e.object);
    if (which > 0 && which < o->count()) o->object(which).subtract = subtract;
    return o;
}

int currentObject(const Effect& e, int chosen) {
    const int n = e.object ? e.object->count() : 1;
    return std::clamp(chosen, 0, n - 1);
}

std::shared_ptr<const ObjectMask> segmentClipObjectFrame(const Project& p, const Sequence& s, const Clip& c,
                                                         const ObjectMask& object, FrameTime local, std::string* error, int which) {
    const MediaItem* m = videoMedia(p, c, error);
    if (!m) return nullptr;
    auto o = std::make_shared<ObjectMask>(objectFor(s, *m, &object));
    const int64_t n = o->frameAt(sourceSeconds(s, c, local));
    ObjectMask& t = objectIn(*o, which);
    auto it = t.prompts.find(n);
    if (it == t.prompts.end() || it->second.empty()) {
        // No clicks left on this frame: it is no longer segmented.
        t.frames.erase(n);
        return o;
    }
    VideoDecoder dec;
    if (!dec.open(m->path, error)) return nullptr;
    Frame16Ptr f = modelFrame(dec, *m, *o, n);
    if (!f) {
        if (error) *error = "Cannot decode the frame";
        return nullptr;
    }
    ObjectTracker tracker;
    SegmentResult r;
    if (!tracker.step(*f, it->second, r, error)) return nullptr;
    t.frames[n] = packObjectLogits(r.logits.data());
    return o;
}

std::shared_ptr<const ObjectMask> trackClipObject(const Project& p, const Sequence& s, const Clip& c, const ObjectMask& object,
                                                  FrameTime fromLocal, bool forward, const TrackProgress& progress,
                                                  const std::atomic<bool>* cancel, std::string* error, int which) {
    const MediaItem* m = videoMedia(p, c, error);
    if (!m) return nullptr;
    auto o = std::make_shared<ObjectMask>(objectFor(s, *m, &object));
    if (which < 0 || which >= o->count()) {
        if (error) *error = "No such object in the mask";
        return nullptr;
    }
    ObjectMask& t = o->object(which);
    int64_t lo = 0, hi = 0;
    clipFrameRange(s, c, *o, *m, lo, hi);
    fromLocal = std::clamp<FrameTime>(fromLocal, 0, std::max<FrameTime>(0, c.duration - 1));
    const int64_t from = std::clamp(o->frameAt(sourceSeconds(s, c, fromLocal)), lo, hi);
    // Media direction: the clip's direction, flipped for reversed clips.
    const bool mediaForward = (sourceSeconds(s, c, std::max<FrameTime>(0, c.duration - 1)) >= sourceSeconds(s, c, 0)) == forward;
    const int dir = mediaForward ? 1 : -1;
    // Start at the nearest clicked frame behind the playhead.
    int64_t start = -1;
    for (const auto& [n, pts] : t.prompts) {
        if (pts.empty() || n < lo || n > hi) continue;
        if (mediaForward ? n <= from && (start < 0 || n > start) : n >= from && (start < 0 || n < start)) start = n;
    }
    if (start < 0) {
        if (error) *error = forward ? "Click the object on this frame, or an earlier one, first"
                                    : "Click the object on this frame, or a later one, first";
        return nullptr;
    }
    const int64_t end = mediaForward ? hi : lo;
    VideoDecoder dec;
    if (!dec.open(m->path, error)) return nullptr;
    ObjectTracker tracker;
    if (!tracker.load(error)) return nullptr;
    const double total = double(std::llabs(end - start) + 1);
    for (int64_t n = start;; n += dir) {
        if (cancel && cancel->load()) {
            if (error) error->clear();
            return nullptr;
        }
        Frame16Ptr f = modelFrame(dec, *m, *o, n);
        if (!f) break;  // past the media's last frame
        static const std::vector<ObjectPoint> none;
        auto it = t.prompts.find(n);
        SegmentResult r;
        if (!tracker.step(*f, it != t.prompts.end() ? it->second : none, r, error)) return nullptr;
        t.frames[n] = packObjectLogits(r.logits.data());
        if (progress) progress(double(std::llabs(n - start) + 1) / total);
        if (n == end) break;
    }
    return o;
}

}  // namespace montage
