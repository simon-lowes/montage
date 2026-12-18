#include "render/Spherical.h"

#include <algorithm>
#include <cmath>

#include "core/Effects.h"

namespace montage {

namespace {

constexpr double kDeg = M_PI / 180;

struct Mat3 {
    double m[3][3];
    void apply(double& x, double& y, double& z) const {
        const double a = m[0][0] * x + m[0][1] * y + m[0][2] * z, b = m[1][0] * x + m[1][1] * y + m[1][2] * z,
                     c = m[2][0] * x + m[2][1] * y + m[2][2] * z;
        x = a, y = b, z = c;
    }
};

Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}

// The camera's turn: roll about the view axis, then pitch up, then yaw right (x right, y up, z ahead).
Mat3 cameraTurn(double yaw, double pitch, double roll) {
    const double cy = std::cos(yaw * kDeg), sy = std::sin(yaw * kDeg), cp = std::cos(pitch * kDeg), sp = std::sin(pitch * kDeg),
                 cr = std::cos(roll * kDeg), sr = std::sin(roll * kDeg);
    const Mat3 Y{{{cy, 0, sy}, {0, 1, 0}, {-sy, 0, cy}}};
    const Mat3 P{{{1, 0, 0}, {0, cp, sp}, {0, -sp, cp}}};
    const Mat3 R{{{cr, sr, 0}, {-sr, cr, 0}, {0, 0, 1}}};
    return mul(Y, mul(P, R));
}

// Bilinear, wrapping round in longitude (clamped at the edges of a picture of less than the whole sphere) and
// clamped at the poles.
void sample(const Image& src, double x, double y, float* out, bool wrap) {
    const int W = src.width, H = src.height;
    x -= 0.5, y = std::clamp(y - 0.5, 0.0, double(H - 1));
    if (!wrap) x = std::clamp(x, 0.0, double(W - 1));
    const double fx = std::floor(x), fy = std::floor(y);
    const float tx = float(x - fx), ty = float(y - fy);
    const int x0 = ((int(fx) % W) + W) % W, x1 = wrap ? (x0 + 1) % W : std::min(W - 1, x0 + 1);
    const int y0 = int(fy), y1 = std::min(H - 1, y0 + 1);
    const float* a = src.at(x0, y0);
    const float* b = src.at(x1, y0);
    const float* c = src.at(x0, y1);
    const float* d = src.at(x1, y1);
    for (int k = 0; k < 4; ++k) out[k] = (a[k] * (1 - tx) + b[k] * tx) * (1 - ty) + (c[k] * (1 - tx) + d[k] * tx) * ty;
}

}  // namespace

double projectionSpan(const std::string& projection) { return projection == "vr180" ? 180.0 : 360.0; }

void equirectPoint(double yaw, double pitch, int w, int h, double& x, double& y) {
    x = (yaw / 360 + 0.5) * w;
    y = (0.5 - pitch / 180) * h;
}

namespace {

// A view's way into the sphere: from a point of the view (fractions of its width and height) to the equirectangular
// picture's (its longitude across `span`, its latitude down; fx may be past 0..1 for the whole sphere, where it wraps).
struct ViewMap {
    Mat3 turn;
    bool flat = true, tunnel = false, littlePlanet = false, whole = true;
    double half = 1, across = 2 * M_PI;
    ViewMap(double yaw, double pitch, double roll, double fov, SphereView view, double span) : turn(cameraTurn(yaw, pitch, roll)) {
        flat = view == SphereView::Flat, tunnel = view == SphereView::Tunnel, littlePlanet = view == SphereView::LittlePlanet;
        across = std::clamp(span, 1.0, 360.0) * kDeg;
        whole = across >= 2 * M_PI - 1e-9;
        half = flat ? std::tan(std::clamp(fov, 1.0, 170.0) * kDeg / 2)          // the image plane at z = 1
                    : 2 * std::tan(std::clamp(fov, 1.0, 330.0) * kDeg / 4);  // stereographic radius at the edge
    }
    // False behind a VR180 camera (nothing was shot there).
    bool at(double fu, double fv, double aspect, double& fx, double& fy) const {
        // Across the width -half..half, square pixels.
        const double u = (fu * 2 - 1) * half, v = (1 - fv * 2) * half * aspect;
        double x, y, z;
        if (flat) {
            x = u, y = v, z = 1;
        } else {
            // The angle from straight down (little planet) or up (tunnel): rho = 2 tan(angle / 2).
            const double rho = std::hypot(u, v), a = 2 * std::atan(rho / 2);
            const double s = rho > 1e-12 ? std::sin(a) / rho : 0;
            x = u * s, z = v * s, y = littlePlanet ? -std::cos(a) : std::cos(a);
            if (tunnel) z = -z;
        }
        turn.apply(x, y, z);
        const double lon = std::atan2(x, z), lat = std::atan2(y, std::hypot(x, z));
        fx = lon / across + 0.5;
        fy = 0.5 - lat / M_PI;
        return whole || (fx >= 0 && fx <= 1);
    }
};

}  // namespace

Image reframeEquirect(const Image& equirect, double yaw, double pitch, double roll, double fov, SphereView view, int w,
                      int h, double span) {
    if (equirect.empty() || w <= 0 || h <= 0) return {};
    Image out(w, h, Image::Uninitialized{});
    const ViewMap map(yaw, pitch, roll, fov, view, span);
    const double W = equirect.width, H = equirect.height, aspect = double(h) / w;
    parallelRows(h, [&](int y0, int y1) {
        for (int py = y0; py < y1; ++py) {
            float* row = out.row(py);
            for (int px = 0; px < w; ++px) {
                double fx, fy;
                float* o = row + size_t(px) * 4;
                if (!map.at((px + 0.5) / w, (py + 0.5) / h, aspect, fx, fy)) {
                    o[0] = o[1] = o[2] = o[3] = 0;  // behind a VR180 camera: nothing was shot
                    continue;
                }
                sample(equirect, fx * W, fy * H, o, map.whole);
            }
        }
    });
    return out;
}

ValueMap reframeEquirectValues(const ValueMap& equirect, double yaw, double pitch, double roll, double fov, SphereView view, int w, int h,
                               double span) {
    ValueMap out;
    if (equirect.empty() || w <= 0 || h <= 0 || equirect.values.size() < size_t(equirect.width) * size_t(equirect.height)) return out;
    out.width = w, out.height = h;
    out.values.assign(size_t(w) * size_t(h), 0.0f);
    const ViewMap map(yaw, pitch, roll, fov, view, span);
    const int W = equirect.width, H = equirect.height;
    const double aspect = double(h) / w;
    parallelRows(h, [&](int y0, int y1) {
        for (int py = y0; py < y1; ++py)
            for (int px = 0; px < w; ++px) {
                double fx, fy;
                if (!map.at((px + 0.5) / w, (py + 0.5) / h, aspect, fx, fy)) continue;  // (behind a VR180 camera: none)
                // (bilinear as the picture is sampled: round in longitude, clamped at the poles)
                double x = fx * W - 0.5, y = std::clamp(fy * H - 0.5, 0.0, double(H - 1));
                if (!map.whole) x = std::clamp(x, 0.0, double(W - 1));
                const double gx = std::floor(x), gy = std::floor(y);
                const float tx = float(x - gx), ty = float(y - gy);
                const int x0 = ((int(gx) % W) + W) % W, x1 = map.whole ? (x0 + 1) % W : std::min(W - 1, x0 + 1);
                const int ya = int(gy), yb = std::min(H - 1, ya + 1);
                auto v = [&](int X, int Y) { return equirect.values[size_t(Y) * size_t(W) + size_t(X)]; };
                out.values[size_t(py) * size_t(w) + size_t(px)] =
                    (v(x0, ya) * (1 - tx) + v(x1, ya) * tx) * (1 - ty) + (v(x0, yb) * (1 - tx) + v(x1, yb) * tx) * ty;
            }
    });
    return out;
}

bool reframeSourcePoint(double yaw, double pitch, double roll, double fov, SphereView view, double span, double aspect, double u, double v,
                        double& fx, double& fy) {
    const ViewMap map(yaw, pitch, roll, fov, view, span);
    if (!map.at(u, v, aspect, fx, fy)) return false;
    if (map.whole) fx -= std::floor(fx);  // (round the sphere)
    return true;
}

namespace edit {

Result setReframe360(Project& p, Sequence& s, Id clip, const ReframeView& view, FrameTime key) {
    const auto loc = locate(s, clip);
    Clip* c = clipById(s, clip);
    if (!loc || !c) return Result::fail("No such clip");
    const MediaItem* m = c->mediaId ? p.findMedia(c->mediaId) : nullptr;
    if (loc->track.kind != TrackKind::Video || !m || !m->hasVideo || m->kind == MediaKind::Sequence)
        return Result::fail("Reframe 360° works on clips of 360° footage");
    if (key >= c->duration) return Result::fail("The key is past the end of the clip");
    auto it = std::find_if(c->effects.begin(), c->effects.end(), [](const Effect& e) { return e.type == "reframe_360"; });
    if (it == c->effects.end()) {
        c->effects.insert(c->effects.begin(), makeEffect(p, "reframe_360"));
        it = c->effects.begin();
    }
    it->enabled = true;
    auto put = [&](const char* name, const std::optional<double>& v) {
        if (!v) return;
        Param& prm = it->params[name];
        if (key >= 0) {
            prm.addKey(key, *v, Interp::Smooth);
        } else {
            prm.keys.clear();
            prm.value = *v;
        }
    };
    put("yaw", view.yaw);
    put("pitch", view.pitch ? std::optional<double>(std::clamp(*view.pitch, -90.0, 90.0)) : std::nullopt);
    put("roll", view.roll);
    put("fov", view.fov ? std::optional<double>(std::clamp(*view.fov, 20.0, 330.0)) : std::nullopt);
    if (view.projection) {
        Param& prm = it->params["projection"];
        prm.keys.clear();
        prm.value = double(int(*view.projection));
    }
    return {};
}

}  // namespace edit

}  // namespace montage
