#include "render/MarkMapping.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/Numbers.h"
#include "render/Compositor.h"
#include "render/Processing.h"
#include "render/Spherical.h"
#include "render/VideoFx.h"

namespace montage {

namespace {

// An effect run on the source frame as it is read (before the rest of the clip's effects).
bool onSource(const Effect& e) { return e.type == "dust_spots" || e.type == "dirt_removal"; }

// What lies between the target and the screen.
struct Path {
    std::vector<const Effect*> movers;  // in the order they run
    const Effect* reframe = nullptr;    // the view into the sphere, for a source-stage target
    double span = 360;
    double mw = 0, mh = 0;              // the clip's frame (the view's, under Reframe 360°)
    double ew = 0, eh = 0;              // the target's picture
    double seconds = 0;                 // media time, for Stabilize
};

bool pathOf(const Project& p, const Sequence& s, const Clip& c, const Effect& target, FrameTime lt, Path& out) {
    out = {};
    if (!clipFrameSize(p, s, c, out.mw, out.mh) || out.mw < 1 || out.mh < 1) return false;
    out.ew = out.mw, out.eh = out.mh;
    const bool source = onSource(target);
    bool after = source;
    for (const Effect& e : c.effects) {
        if (&e == &target || e.id == target.id) {
            after = true;
            continue;
        }
        if (!after || !e.enabled) continue;
        if (e.type == "stabilize" || e.type == "rolling_shutter" || e.type == "lens_correction") out.movers.push_back(&e);
    }
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (source && m && m->width > 0 && m->height > 0)
        for (const Effect& e : c.effects)
            if (e.enabled && e.type == "reframe_360") {
                out.reframe = &e;
                out.span = projectionSpan(m->projection);
                out.ew = m->width, out.eh = m->height;
                break;
            }
    // (as the compositor reads the frame: Stabilize follows video only)
    out.seconds = -1;
    if (m && m->kind == MediaKind::Video) {
        const double fd = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
        out.seconds = std::clamp(c.sourceFrameAt(c.start + lt) / std::max(1e-9, s.fpsValue()), 0.0, std::max(0.0, m->duration - fd * 0.5));
    }
    return true;
}

bool forward(const Path& path, FrameTime lt, double u, double v, double& mu, double& mv) {
    double x = u * path.mw, y = v * path.mh;
    const int W = int(std::lround(path.mw)), H = int(std::lround(path.mh));
    for (auto it = path.movers.rbegin(); it != path.movers.rend(); ++it) {
        const Effect& e = **it;
        double sx = x, sy = y;
        if (e.type == "lens_correction") vfx::lensCorrectionSourcePoint(e, lt, W, H, x, y, sx, sy);
        else if (!stabilizeSourcePoint(e, lt, path.seconds, W, H, x, y, sx, sy)) return false;
        if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
        x = sx, y = sy;
    }
    mu = x / path.mw, mv = y / path.mh;
    if (path.reframe) {
        const Effect& r = *path.reframe;
        const double u0 = mu, v0 = mv;
        if (!reframeSourcePoint(r.p("yaw", lt, 0), r.p("pitch", lt, 0), r.p("roll", lt, 0), r.p("fov", lt, 100),
                                SphereView(std::clamp(wholeInt(r.p("projection", lt, 0)), 0, 2)), path.span, path.mh / path.mw, u0, v0, mu, mv))
            return false;
    }
    return true;
}

}  // namespace

bool marksMoved(const Sequence&, const Clip& c, const Effect& target) {
    bool after = onSource(target);
    for (const Effect& e : c.effects) {
        if (e.id == target.id) {
            after = true;
            continue;
        }
        if (e.enabled && ((after && (e.type == "stabilize" || e.type == "rolling_shutter" || e.type == "lens_correction")) ||
                          (onSource(target) && e.type == "reframe_360")))
            return true;
    }
    return false;
}

bool markFrameSize(const Project& p, const Sequence& s, const Clip& c, const Effect& target, double& w, double& h) {
    Path path;
    if (!pathOf(p, s, c, target, 0, path)) return false;
    w = path.ew, h = path.eh;
    return true;
}

bool shownToMarkPoint(const Project& p, const Sequence& s, const Clip& c, const Effect& target, FrameTime lt, double u, double v, double& mu,
                      double& mv) {
    Path path;
    if (!pathOf(p, s, c, target, lt, path) || !forward(path, lt, u, v, mu, mv)) return false;
    return mu >= 0 && mv >= 0 && mu <= 1 && mv <= 1;
}

bool markToShownPoint(const Project& p, const Sequence& s, const Clip& c, const Effect& target, FrameTime lt, double mu, double mv, double& u,
                      double& v) {
    Path path;
    if (!pathOf(p, s, c, target, lt, path)) return false;
    if (path.movers.empty() && !path.reframe) {
        u = mu, v = mv;
        return true;
    }
    // (round the whole sphere, the way across that is nearer)
    const bool wraps = path.reframe && path.span >= 360;
    auto miss = [&](double au, double av, double& dx, double& dy) {
        double fu, fv;
        if (!forward(path, lt, au, av, fu, fv)) return false;
        dx = mu - fu, dy = mv - fv;
        if (wraps) dx -= std::round(dx);
        // (in the target's pixels, so both ways count alike)
        dx *= path.ew, dy *= path.eh;
        return true;
    };
    double bu = -1, bv = -1, best = 1e300;
    for (int j = 0; j <= 24; ++j)
        for (int i = 0; i <= 24; ++i) {
            const double au = -0.1 + 1.2 * i / 24, av = -0.1 + 1.2 * j / 24;
            double dx, dy;
            if (miss(au, av, dx, dy) && dx * dx + dy * dy < best) best = dx * dx + dy * dy, bu = au, bv = av;
        }
    if (best > 1e299) return false;
    // Newton's method on the shown point, the Jacobian by differences.
    for (int it = 0; it < 40 && best > 1e-10; ++it) {
        const double h = 1e-5;
        double dx, dy, ax, ay, bx, by;
        if (!miss(bu, bv, dx, dy) || !miss(bu + h, bv, ax, ay) || !miss(bu, bv + h, bx, by)) break;
        // d(miss)/du = -(d forward / du)
        const double j00 = -(ax - dx) / h, j10 = -(ay - dy) / h, j01 = -(bx - dx) / h, j11 = -(by - dy) / h;
        const double det = j00 * j11 - j01 * j10;
        if (std::fabs(det) < 1e-12) break;
        double su = (j11 * dx - j01 * dy) / det, sv = (-j10 * dx + j00 * dy) / det;
        // (halved until it gets nearer)
        bool better = false;
        for (int k = 0; k < 12 && !better; ++k, su /= 2, sv /= 2) {
            double nx, ny;
            if (miss(bu + su, bv + sv, nx, ny) && nx * nx + ny * ny < best) {
                bu += su, bv += sv, best = nx * nx + ny * ny;
                better = true;
            }
        }
        if (!better) break;
    }
    if (best > 0.01 * 0.01) return false;  // (within a hundredth of a pixel)
    u = bu, v = bv;
    return true;
}

}  // namespace montage
