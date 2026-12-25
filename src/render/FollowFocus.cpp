#include "FollowFocus.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

#include "core/Interpretation.h"
#include "core/Numbers.h"
#include "core/ObjectMask.h"
#include "media/FaceTracks.h"
#include "media/Tracking.h"
#include "media/VideoDepth.h"
#include "render/Spherical.h"

namespace montage {

std::vector<double> pullFocus(const std::vector<double>& target, double fps, double ease) {
    std::vector<double> held(target.size(), -1);
    // Lost frames hold the last distance (the first ones take the first found).
    double last = -1;
    for (size_t i = 0; i < target.size(); ++i) {
        if (target[i] >= 0) last = target[i];
        held[i] = last;
    }
    for (size_t i = held.size(); i-- > 0;)
        if (held[i] < 0) held[i] = i + 1 < held.size() ? held[i + 1] : 0.5;
    if (ease <= 0 || held.empty()) return held;
    // A Gaussian over the frames around each, `ease` seconds across (two standard deviations): the move eased into and
    // out of, centred on it as a puller who knows the shot times it, not trailing it.
    const double sigma = std::max(1e-3, ease * std::max(1.0, fps) / 2);
    const int reach = int(std::ceil(3 * sigma));
    std::vector<double> out(held.size());
    for (size_t i = 0; i < held.size(); ++i) {
        double sum = 0, weight = 0;
        for (int k = -reach; k <= reach; ++k) {
            const long j = long(i) + k;
            if (j < 0 || j >= long(held.size())) continue;
            const double w = std::exp(-k * k / (2 * sigma * sigma));
            sum += held[size_t(j)] * w, weight += w;
        }
        out[i] = sum / weight;
    }
    return out;
}

namespace {

double median(std::vector<float>& v) {
    if (v.empty()) return -1;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}

// The depth inside a box (fractions of the frame, turned by `rotation` degrees about its centre), sampled on a grid.
double boxDepth(const DepthMap& d, double cx, double cy, double w, double h, double rotation) {
    std::vector<float> v;
    const double cr = std::cos(rotation * M_PI / 180), sn = std::sin(rotation * M_PI / 180);
    const int n = 15;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const double rx = ((i + 0.5) / n - 0.5) * w, ry = ((j + 0.5) / n - 0.5) * h;
            const double u = cx + rx * cr - ry * sn, vv = cy + rx * sn + ry * cr;
            if (u >= 0 && vv >= 0 && u <= 1 && vv <= 1) v.push_back(d.at(u, vv));
        }
    return median(v);
}

// The depth inside a region of the sphere (a view `size` degrees across about its direction, sampled on a grid) of an
// equirectangular picture's depth covering `span` degrees.
double sphereDepth(const DepthMap& d, const SphereRegion& r, double span) {
    std::vector<float> v;
    const int n = 15;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            double yaw, pitch, u, vv;
            sphereViewDirection(r.yaw, r.pitch, r.size, (i + 0.5) / n * 2 - 1, 1 - (j + 0.5) / n * 2, yaw, pitch);
            sphereToEquirect(yaw, pitch, span, u, vv);
            if (u >= 0 && u <= 1) v.push_back(d.at(u, vv));
        }
    return median(v);
}

// Simplified to the keys that keep it within `tolerance` (Ramer–Douglas–Peucker on frame and value).
void keepKeys(const std::vector<double>& v, size_t a, size_t b, double tolerance, std::vector<bool>& keep) {
    if (b <= a + 1) return;
    double worst = 0;
    size_t at = a;
    for (size_t i = a + 1; i < b; ++i) {
        const double line = v[a] + (v[b] - v[a]) * double(i - a) / double(b - a);
        if (const double d = std::fabs(v[i] - line); d > worst) worst = d, at = i;
    }
    if (worst <= tolerance) return;
    keep[at] = true;
    keepKeys(v, a, at, tolerance, keep);
    keepKeys(v, at, b, tolerance, keep);
}

}  // namespace

bool clipMediaRange(const Project& p, const Sequence& seq, const Clip& c, std::string& path, double& from, double& to) {
    const MediaItem* m = c.isGenerator() ? nullptr : p.findMedia(c.mediaId);
    if (!m || m->kind != MediaKind::Video || !m->hasVideo || c.duration <= 0) return false;
    // (A view reframed from 360° takes its depth from the view, not the analysis of the whole sphere.)
    for (const Effect& e : c.effects)
        if (e.enabled && e.type == "reframe_360") return false;
    const double frameSeconds = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
    from = 1e300, to = -1e300;
    for (FrameTime i = 0; i < c.duration; ++i) {
        const double t = std::clamp(c.sourceFrameAt(c.start + i) / seq.fpsValue(), 0.0, std::max(0.0, m->duration - frameSeconds * 0.5));
        from = std::min(from, t), to = std::max(to, t);
    }
    path = m->path;
    return true;
}

namespace {

// What is analysed for the clip's depth: the file (the whole sphere, for a view reframed from 360°: each view is its
// part of it), and the right eye's picture too for stereo footage (analysed on its own, as the eyes differ, then
// stretched as the left is), over the media seconds the clip shows.
bool clipDepthFiles(const Project& p, const Sequence& seq, const Clip& c, std::vector<std::string>& paths, double& from, double& to) {
    const MediaItem* m = c.isGenerator() ? nullptr : p.findMedia(c.mediaId);
    if (!m || m->kind != MediaKind::Video || !m->hasVideo || c.duration <= 0 || !c.layer.empty()) return false;
    const double frameSeconds = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
    from = 1e300, to = -1e300;
    for (FrameTime i = 0; i < c.duration; ++i) {
        const double t = std::clamp(c.sourceFrameAt(c.start + i) / seq.fpsValue(), 0.0, std::max(0.0, m->duration - frameSeconds * 0.5));
        from = std::min(from, t), to = std::max(to, t);
    }
    paths = {m->path};
    if (!m->stereo.empty()) paths.push_back(eyePath(m->path, 1));
    return true;
}

}  // namespace

bool analyzeClipDepth(const Project& p, const Sequence& seq, const Clip& c, int size, const std::function<bool(double)>& progress,
                      std::string* error) {
    std::vector<std::string> paths;
    double from, to;
    if (!clipDepthFiles(p, seq, c, paths, from, to)) {
        if (error) *error = "Steady depth is for video clips";
        return false;
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        const double share = 1.0 / double(paths.size()), at = double(i) * share;
        const std::function<bool(double)> part = progress ? std::function<bool(double)>([&](double f) { return progress(at + f * share); })
                                                          : std::function<bool(double)>();
        if (!analyzeVideoDepth(FramesOf(*p.findMedia(c.mediaId), paths[i]), from, to, size, part, error)) return false;
    }
    // (a stereo clip's eyes stretched alike: one distance one depth in both, not each eye's own stretch)
    return paths.size() < 2 || shareAnalysedDepthRange(paths, error);
}

bool clipDepthAnalysed(const Project& p, const Sequence& seq, const Clip& c) {
    std::vector<std::string> paths;
    double from, to;
    if (!clipDepthFiles(p, seq, c, paths, from, to)) return false;
    const MediaItem* m = p.findMedia(c.mediaId);
    const double frameSeconds = m && m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
    for (const std::string& path : paths) {
        double a, b, step;
        if (!analysedDepthRange(path, a, b, &step)) return false;
        // (analysed every few frames above 30 a second: the last analysed frame can be up to a step before the clip's last)
        if (!(a <= from + frameSeconds * 0.5 && b >= to - std::max(step, frameSeconds) + 1e-6)) return false;
    }
    return true;
}

bool followFocus(const Project& p, const Sequence& seq, const Clip& c, const Effect& e, const FollowFocusSettings& s, Param& focus,
                 const std::function<bool(double)>& progress, std::string* error) {
    auto fail = [&](const char* why) {
        if (error && error->empty()) *error = why;
        return false;
    };
    if (c.duration <= 0) return fail("The clip is empty");
    const MediaItem* m = c.isGenerator() ? nullptr : p.findMedia(c.mediaId);
    // A view reframed from 360° footage: the target is followed on the sphere, its depth the sphere's analysis there.
    const Effect* view = nullptr;
    for (const Effect& x : c.effects)
        if (x.enabled && x.type == "reframe_360") view = &x;
    std::string mediaPath;
    double mediaFrom, mediaTo;
    if (!m || (view ? m->kind != MediaKind::Video || !m->hasVideo : !clipMediaRange(p, seq, c, mediaPath, mediaFrom, mediaTo)))
        return fail("Follow Focus is for video clips");
    if (s.target == FocusTarget::Object && (!e.object || e.object->frames.empty()))
        return fail("Pick the object first: set the effect's mask to Object and click it on the monitor, then track it");
    const double fps = seq.fpsValue();
    const double frameSeconds = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
    auto mediaTime = [&](FrameTime local) {
        return std::clamp(c.sourceFrameAt(c.start + std::clamp<FrameTime>(local, 0, c.duration - 1)) / fps, 0.0,
                          std::max(0.0, m->duration - frameSeconds * 0.5));
    };
    std::vector<double> times(size_t(c.duration));
    for (FrameTime i = 0; i < c.duration; ++i) times[size_t(i)] = mediaTime(i);
    const double first = *std::min_element(times.begin(), times.end()), last = *std::max_element(times.begin(), times.end());
    // Depth across the clip: its analysis, made now where it does not reach.
    std::atomic<bool> cancelled{false};
    auto stage = [&](double from, double to) {
        return [&progress, &cancelled, from, to](double f) {
            if (progress && !progress(from + (to - from) * f)) cancelled = true;
            return !cancelled;
        };
    };
    if (!clipDepthAnalysed(p, seq, c)) {
        if (!videoDepthAvailable() || !videoDepthModel().installed()) return fail("Follow Focus needs the video depth model");
        if (!analyzeClipDepth(p, seq, c, s.size, stage(0, 0.6), error)) return false;
    }
    const double at = mediaTime(s.at);
    std::vector<double> target(times.size(), -1);
    // On a 360° view, the point picked in the view as a direction on the sphere (and where it is in the footage).
    const double span = projectionSpan(m->projection);
    double pickX = s.x, pickY = s.y;
    SphereRegion picked;
    if (view) {
        const double yaw = view->p("yaw", s.at, 0), pitch = view->p("pitch", s.at, 0), roll = view->p("roll", s.at, 0),
                     fov = view->p("fov", s.at, 100);
        const SphereView shape = SphereView(std::clamp(wholeInt(view->p("projection", s.at, 0)), 0, 2));
        const double aspect = double(std::max(1, seq.height)) / std::max(1, seq.width);
        if (!reframeSourcePoint(yaw, pitch, roll, fov, shape, span, aspect, s.x, s.y, pickX, pickY))
            return fail("The point is behind the 360° camera");
        equirectToSphere(pickX, pickY, span, picked.yaw, picked.pitch);
        // (a box as the flat tracker's, 6% of the view across)
        picked.size = std::clamp(0.06 * (shape == SphereView::Flat ? std::clamp(fov, 20.0, 170.0) : 120.0), 1.5, 20.0);
    }
    if (s.target == FocusTarget::Point && view) {
        // Tracked on the sphere from its frame to either end (across the footage's edges and near its poles alike).
        const std::vector<SphereRegion> ahead =
            trackSphereRegion(*m, at, last, picked, span, stage(0.6, 0.75), &cancelled, error);
        const std::vector<SphereRegion> behind = at > first ? trackSphereRegion(*m, at, first, picked, span, stage(0.75, 0.9), &cancelled, error)
                                                            : std::vector<SphereRegion>{picked};
        if (cancelled) return fail("Cancelled");
        if (ahead.empty() && behind.empty()) return fail("The point could not be tracked");
        const double mfps = 1 / frameSeconds;
        for (size_t i = 0; i < times.size(); ++i) {
            const double k = (times[i] - at) * mfps;
            const std::vector<SphereRegion>& run = k >= 0 ? ahead : behind;
            const long n = long(std::lround(std::fabs(k)));
            if (run.empty() || n >= long(run.size())) continue;  // lost by then
            if (auto d = analysedDepth(m->path, times[i])) target[i] = sphereDepth(*d, run[size_t(n)], span);
        }
    } else if (s.target == FocusTarget::Point) {
        // A small box round the point, tracked from its frame to either end.
        const double aspect = m->height > 0 ? double(m->width) / m->height : 16.0 / 9;
        TrackRegion start;
        start.x = s.x, start.y = s.y, start.w = 0.06, start.h = 0.06 * aspect;
        const std::vector<TrackRegion> ahead = trackRegion(*m, at, last, start, MotionModel::TranslationScale, stage(0.6, 0.75), &cancelled, error);
        const std::vector<TrackRegion> behind = at > first ? trackRegion(*m, at, first, start, MotionModel::TranslationScale, stage(0.75, 0.9), &cancelled, error)
                                                           : std::vector<TrackRegion>{start};
        if (cancelled) return fail("Cancelled");
        if (ahead.empty() && behind.empty()) return fail("The point could not be tracked");
        const double mfps = 1 / frameSeconds;
        for (size_t i = 0; i < times.size(); ++i) {
            const double k = (times[i] - at) * mfps;
            const std::vector<TrackRegion>& run = k >= 0 ? ahead : behind;
            const long n = long(std::lround(std::fabs(k)));
            if (run.empty() || n >= long(run.size())) continue;  // lost by then
            const TrackRegion& r = run[size_t(n)];
            if (auto d = analysedDepth(m->path, times[i])) target[i] = boxDepth(*d, r.x, r.y, r.w, r.h, r.rotation);
        }
    } else if (s.target == FocusTarget::Face) {
        FaceTracks tracks;
        if (!trackFaces(*m, first, last, tracks, stage(0.6, 0.9), error)) return false;
        // The face nearest the point on its frame (or, with none there, the nearest to it where each face is first seen).
        int chosen = -1;
        double best = 1e9;
        auto consider = [&](double when) {
            for (const TrackedFace& f : trackedFacesAt(tracks, when, 2)) {
                double dx = f.box.x + f.box.w / 2 - pickX;
                const double dy = f.box.y + f.box.h / 2 - pickY;
                if (view && span >= 360) dx -= std::round(dx);  // (the sphere's footage wraps across its edges)
                if (const double dist = dx * dx + dy * dy; dist < best) best = dist, chosen = f.track;
            }
        };
        consider(at);
        if (chosen < 0)
            for (const FaceTrack& t : tracks.tracks)
                if (!t.boxes.empty()) consider(t.boxes.front().time);
        if (chosen < 0) return fail("No face was found in the clip");
        for (size_t i = 0; i < times.size(); ++i)
            for (const TrackedFace& f : trackedFacesAt(tracks, times[i], 2))
                if (f.track == chosen)
                    if (auto d = analysedDepth(m->path, times[i]))
                        // (the middle of the face: its box reaches past the cheeks and hair)
                        target[i] = boxDepth(*d, f.box.x + f.box.w / 2, f.box.y + f.box.h / 2, f.box.w * 0.5, f.box.h * 0.5, 0);
    } else {
        std::vector<float> logits;
        for (size_t i = 0; i < times.size(); ++i) {
            if (!e.object->maskLogitsAt(times[i], logits) || logits.size() != size_t(kObjectGrid) * kObjectGrid) continue;
            auto d = analysedDepth(m->path, times[i]);
            if (!d) continue;
            std::vector<float> inside;
            for (int y = 0; y < kObjectGrid; y += 2)
                for (int x = 0; x < kObjectGrid; x += 2)
                    if (logits[size_t(y) * kObjectGrid + size_t(x)] > 0) inside.push_back(d->at((x + 0.5) / kObjectGrid, (y + 0.5) / kObjectGrid));
            if (inside.size() >= 4) target[i] = median(inside);
        }
    }
    if (std::none_of(target.begin(), target.end(), [](double v) { return v >= 0; })) return fail("The target was not found on any frame");
    const std::vector<double> pulled = pullFocus(target, fps, s.ease);
    std::vector<double> pct(pulled.size());
    for (size_t i = 0; i < pulled.size(); ++i) pct[i] = std::clamp(pulled[i] * 100, 0.0, 100.0);
    std::vector<bool> keep(pct.size(), false);
    keep.front() = keep.back() = true;
    keepKeys(pct, 0, pct.size() - 1, 0.25, keep);
    focus = Param(pct.front());
    for (size_t i = 0; i < pct.size(); ++i)
        if (keep[i]) focus.addKey(FrameTime(i), pct[i]);
    if (progress) progress(1.0);
    return true;
}

}  // namespace montage
