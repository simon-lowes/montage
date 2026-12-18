#include "SplatRender.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <thread>

namespace montage {

namespace {

constexpr int kTile = 16;
constexpr double kPi = 3.14159265358979323846;
constexpr double kBlur = 0.3;  // px², added to each splat's covariance on the screen
constexpr size_t kMaxEntries = size_t(1) << 27;  // splats in all the tiles together (512 MB of indices)
constexpr uint64_t kShadowMapsOfWork = 64;      // texels a shadow map's splats reach in all, in whole maps

using M3 = std::array<double, 9>;  // row-major

float linearToSrgb(float v) {
    v = std::max(0.0f, v);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}

double srgbToLinear(double v) {
    v = std::max(0.0, v);
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

// Splat i's rotation as a matrix (row-major: its own axes are the columns).
std::array<double, 9> splatAxes(const SplatCloud& c, size_t i) {
    const float* rq = &c.rotations[i * 4];
    const double x = rq[0], y = rq[1], z = rq[2], w = rq[3];
    return {1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y),
            2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
            2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y)};
}

M3 mul(const M3& a, const M3& b) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[size_t(i * 3 + j)] = a[size_t(i * 3)] * b[size_t(j)] + a[size_t(i * 3 + 1)] * b[size_t(3 + j)] + a[size_t(i * 3 + 2)] * b[size_t(6 + j)];
    return r;
}

// What every splat is projected with: the cloud's space to the camera's (q = T p + o), the cloud-space eye, the
// screen's matrix, and how far off the picture the Jacobian is taken (as the original does, so splats far to the side
// do not stretch without end).
struct View {
    M3 T{};
    std::array<double, 3> o{}, eye{};
    double a[4] = {1, 0, 0, 1}, sx = 0, sy = 0;
    double nearZ = 1e-3;
    double limLo[2] = {-1e300, -1e300}, limHi[2] = {1e300, 1e300};

    View(const Mat4& place, const ModelCamera& cam) {
        const M3 M{place[0], place[4], place[8], place[1], place[5], place[9], place[2], place[6], place[10]};
        const M3 R{cam.R[0], cam.R[1], cam.R[2], cam.R[3], cam.R[4], cam.R[5], cam.R[6], cam.R[7], cam.R[8]};
        T = mul(R, M);
        const double d[3] = {place[12] - cam.C[0], place[13] - cam.C[1], place[14] - cam.C[2]};
        for (int i = 0; i < 3; ++i) o[size_t(i)] = R[size_t(i * 3)] * d[0] + R[size_t(i * 3 + 1)] * d[1] + R[size_t(i * 3 + 2)] * d[2];
        eye = transformPoint(inverse4(place), cam.C);
        a[0] = cam.screen[0], a[1] = cam.screen[1], a[2] = cam.screen[3], a[3] = cam.screen[4];
        sx = cam.screen[2], sy = cam.screen[5];
        nearZ = cam.nearZ;
    }

    // The picture's own extent in x/z and y/z, widened by 30% each way.
    void limitTo(int w, int h) {
        const double det = a[0] * a[3] - a[1] * a[2];
        if (std::abs(det) < 1e-300) return;
        double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
        for (int corner = 0; corner < 4; ++corner) {
            const double px = (corner & 1 ? w : 0) - sx, py = (corner & 2 ? h : 0) - sy;
            const double u = (a[3] * px - a[1] * py) / det, v = (-a[2] * px + a[0] * py) / det;
            lo[0] = std::min(lo[0], u), hi[0] = std::max(hi[0], u), lo[1] = std::min(lo[1], v), hi[1] = std::max(hi[1], v);
        }
        for (int k = 0; k < 2; ++k) {
            const double mid = (lo[k] + hi[k]) / 2, half = (hi[k] - lo[k]) / 2 * 1.3;
            limLo[k] = mid - half, limHi[k] = mid + half;
        }
    }

    // Splat i's centre in the camera (q) and on the picture; false when it is not in front of the camera.
    bool centre(const SplatCloud& c, size_t i, double q[3], ProjectedSplat& out) const {
        const float* p = &c.positions[i * 3];
        for (int r = 0; r < 3; ++r) q[r] = T[size_t(r * 3)] * p[0] + T[size_t(r * 3 + 1)] * p[1] + T[size_t(r * 3 + 2)] * p[2] + o[size_t(r)];
        if (!(q[2] > nearZ)) return false;
        const double u = q[0] / q[2], v = q[1] / q[2];
        out.x = a[0] * u + a[1] * v + sx;
        out.y = a[2] * u + a[3] * v + sy;
        out.depth = q[2];
        return true;
    }

    // No splat at camera-space q with `largest` as its largest scale and this opacity reaches farther from its centre
    // on the picture than this: its covariance there is (J L) S² (J L)ᵀ, whose largest eigenvalue is at most
    // |J|² |T|² largest² (L being T times a rotation), with the Frobenius norms standing in for the matrices' own.
    double reachBound(const double q[3], double largest, double opacity) const {
        const double u = std::clamp(q[0] / q[2], limLo[0], limHi[0]), v = std::clamp(q[1] / q[2], limLo[1], limHi[1]);
        const double j2 = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]) * (2 + u * u + v * v) / (q[2] * q[2]);
        double t2 = 0;
        for (const double t : T) t2 += t * t;
        const double widest = j2 * t2 * largest * largest * 1.0001 + kBlur;
        return std::sqrt(2 * std::log(255 * opacity) * widest) * 1.0001 + 1e-6;
    }

    bool project(const SplatCloud& c, size_t i, ProjectedSplat& out) const {
        double q[3];
        if (!centre(c, i, q, out)) return false;
        return shape(c, i, q, out);
    }

    // Its covariance on the picture, its centre already found.
    bool shape(const SplatCloud& c, size_t i, const double q[3], ProjectedSplat& out) const {
        const double u = q[0] / q[2], v = q[1] / q[2];
        // Its covariance, R S² Rᵀ, into the camera.
        const M3 L = mul(T, splatAxes(c, i));  // its axes in the camera
        const double s2[3] = {double(c.scales[i * 3]) * c.scales[i * 3], double(c.scales[i * 3 + 1]) * c.scales[i * 3 + 1],
                              double(c.scales[i * 3 + 2]) * c.scales[i * 3 + 2]};
        // The Jacobian of the projection there: J = A [1/z 0 -u/z; 0 1/z -v/z].
        const double uc = std::clamp(u, limLo[0], limHi[0]), vc = std::clamp(v, limLo[1], limHi[1]);
        const double J0[2][3] = {{1 / q[2], 0, -uc / q[2]}, {0, 1 / q[2], -vc / q[2]}};
        double J[2][3];
        for (int r = 0; r < 2; ++r)
            for (int k = 0; k < 3; ++k) J[r][k] = a[r * 2] * J0[0][k] + a[r * 2 + 1] * J0[1][k];
        // Σ' = (J L) S² (J L)ᵀ.
        double G[2][3];
        for (int r = 0; r < 2; ++r)
            for (int k = 0; k < 3; ++k) G[r][k] = J[r][0] * L[size_t(k)] + J[r][1] * L[size_t(3 + k)] + J[r][2] * L[size_t(6 + k)];
        out.xx = G[0][0] * G[0][0] * s2[0] + G[0][1] * G[0][1] * s2[1] + G[0][2] * G[0][2] * s2[2];
        out.xy = G[0][0] * G[1][0] * s2[0] + G[0][1] * G[1][1] * s2[1] + G[0][2] * G[1][2] * s2[2];
        out.yy = G[1][0] * G[1][0] * s2[0] + G[1][1] * G[1][1] * s2[1] + G[1][2] * G[1][2] * s2[2];
        return true;
    }
};

// Runs fn(task) for tasks [0, n): on the shared workers, on `threads` threads, or here.
void eachTask(int n, int threads, const std::function<void(int)>& fn) {
    if (n <= 0) return;
    if (threads == 1) {
        for (int i = 0; i < n; ++i) fn(i);
    } else if (threads <= 0) {
        // (As 16 rows a task, since the shared workers split no finer than 16 rows a band.)
        parallelRows(n * 16, [&](int a, int b) {
            for (int i = (a + 15) / 16; i < (b + 15) / 16; ++i) fn(i);
        });
    } else {
        std::atomic<int> next{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < std::min(threads, n); ++t)
            pool.emplace_back([&] {
                for (int i; (i = next.fetch_add(1)) < n;) fn(i);
            });
        for (std::thread& t : pool) t.join();
    }
}

// A splat ready to blend: its centre, the inverse of its blurred covariance, opacity, colour and depth, and the
// tiles it may touch.
// (`cut`: the power, -ln(255 opacity), below which it is fainter than 1/255, tested on the power itself so that a
// renderer that blends them elsewhere, the GPU compositor, leaves out the same pixels whatever its exp() rounds to;
// `reach`: how far from its centre it can be seen, in pixels.)
struct Drawn {
    float x, y, ia, ib, ic, opacity, r, g, b, depth, cut, reach;
    int tx0, ty0, tx1, ty1;
    bool shown;
};

}  // namespace

bool projectSplat(const SplatCloud& cloud, size_t i, const Mat4& place, const ModelCamera& camera, ProjectedSplat& out) {
    if (i >= cloud.count) return false;
    return View(place, camera).project(cloud, i, out);
}

namespace {

// Each splat projected, coloured and given the tiles it reaches (w x h, at least 1 x 1), those past kMaxEntries in the
// tiles together left out: what renderSplats blends, and splatsForBlending hands on.
std::vector<Drawn> prepareSplats(const SplatCloud& cloud, const Mat4& place, const ModelCamera& camera, int w, int h,
                                 const SplatRenderOptions& options) {
    View view(place, camera);
    view.limitTo(w, h);
    const int tilesX = (w + kTile - 1) / kTile, tilesY = (h + kTile - 1) / kTile;

    std::vector<Drawn> drawn(cloud.count);
    const std::vector<uint8_t>* keep = options.keep && options.keep->size() == cloud.count ? options.keep.get() : nullptr;
    std::atomic<size_t> offeredAll{0}, projectedAll{0}, reachedAll{0};
    // (lit: the place's matrix, the one that carries normals, and how far a splat's size grows placed)
    const SplatLighting* lighting = options.lighting.get();
    const M3 M{place[0], place[4], place[8], place[1], place[5], place[9], place[2], place[6], place[10]};
    M3 normalM{};
    double grow = 1;
    if (lighting) {
        const Mat4 inv = inverse4(place);
        normalM = {inv[0], inv[1], inv[2], inv[4], inv[5], inv[6], inv[8], inv[9], inv[10]};  // (the inverse's transpose)
        grow = std::cbrt(std::fabs(M[0] * (M[4] * M[8] - M[5] * M[7]) - M[1] * (M[3] * M[8] - M[5] * M[6]) + M[2] * (M[3] * M[7] - M[4] * M[6])));
    }
    auto colour = [&](size_t i, const float* p, Drawn& d) {
        const double dir[3] = {p[0] - view.eye[0], p[1] - view.eye[1], p[2] - view.eye[2]};
        const double dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        std::array<float, 3> col = splatColor(cloud, i, dl > 0 ? std::array<double, 3>{dir[0] / dl, dir[1] / dl, dir[2] / dl}
                                                              : std::array<double, 3>{0, 0, 1});
        if (lighting) {
            // Its normal: its shortest axis, into the world, towards the eye.
            const float* sc = &cloud.scales[i * 3];
            const int k = sc[0] <= sc[1] && sc[0] <= sc[2] ? 0 : sc[1] <= sc[2] ? 1 : 2;
            const M3 ax = splatAxes(cloud, i);
            const double a[3] = {ax[size_t(k)], ax[size_t(3 + k)], ax[size_t(6 + k)]};
            std::array<double, 3> n{normalM[0] * a[0] + normalM[1] * a[1] + normalM[2] * a[2], normalM[3] * a[0] + normalM[4] * a[1] + normalM[5] * a[2],
                                    normalM[6] * a[0] + normalM[7] * a[1] + normalM[8] * a[2]};
            const std::array<double, 3> P = transformPoint(place, {p[0], p[1], p[2]});
            const double nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            const double toEye = n[0] * (camera.C[0] - P[0]) + n[1] * (camera.C[1] - P[1]) + n[2] * (camera.C[2] - P[2]);
            for (double& v : n) v = nl > 0 ? v / nl * (toEye < 0 ? -1 : 1) : 0;
            // (its shadow looked for a few of its own sizes towards the light, past itself and its neighbours)
            const double reach = 3 * std::max({sc[0], sc[1], sc[2]}) * grow;
            double light[3] = {lighting->ambient[0], lighting->ambient[1], lighting->ambient[2]};
            for (size_t li = 0; li < lighting->lights.size(); ++li) {
                std::array<double, 3> L;
                double E[3];
                if (!lightReaching(lighting->lights[li], P, L, E)) continue;
                const double c = n[0] * L[0] + n[1] * L[1] + n[2] * L[2];
                if (!(c > 0)) continue;
                const double vis = li < lighting->maps.size() && lighting->maps[li]
                                       ? shadowMapLight(*lighting->maps[li], {P[0] + L[0] * reach, P[1] + L[1] * reach, P[2] + L[2] * reach}, c)
                                       : 1.0;
                for (int ch = 0; ch < 3; ++ch) light[ch] += E[ch] / kPi * c * vis;
            }
            for (int ch = 0; ch < 3; ++ch) {
                const double albedo = cloud.linearColor ? std::max(0.0f, col[size_t(ch)]) : srgbToLinear(col[size_t(ch)]);
                const float lit = float(albedo * light[ch]);
                col[size_t(ch)] = cloud.linearColor ? lit : linearToSrgb(lit);
            }
        }
        d.r = col[0], d.g = col[1], d.b = col[2];
    };
    constexpr size_t kChunk = 4096;
    eachTask(int((cloud.count + kChunk - 1) / kChunk), options.threads, [&](int task) {
        const size_t end = std::min(cloud.count, (size_t(task) + 1) * kChunk);
        size_t offered = 0, projected = 0, reached = 0;
        for (size_t i = size_t(task) * kChunk; i < end; ++i) {
            Drawn& d = drawn[i];
            d.shown = false;
            const float* p = &cloud.positions[i * 3];
            if (options.crop && (p[0] < options.cropLo[0] || p[0] > options.cropHi[0] || p[1] < options.cropLo[1] ||
                                 p[1] > options.cropHi[1] || p[2] < options.cropLo[2] || p[2] > options.cropHi[2]))
                continue;
            if (keep && !(*keep)[i]) continue;
            ++offered;
            ProjectedSplat s;
            double q[3];
            if (cloud.opacities[i] < 1.0f / 255 || !view.centre(cloud, i, q, s)) continue;
            if (options.cullToView || options.points) {
                // Off the picture whatever its shape: passed over here, before its shape and colour cost anything.
                const double reach = options.points ? 0.0
                                                    : view.reachBound(q, std::max({cloud.scales[i * 3], cloud.scales[i * 3 + 1], cloud.scales[i * 3 + 2]}),
                                                                      cloud.opacities[i]);
                if (s.x + reach < 0 || s.x - reach > w || s.y + reach < 0 || s.y - reach > h) continue;
            }
            ++projected;
            if (options.points) {
                d.x = float(s.x), d.y = float(s.y), d.depth = float(s.depth), d.opacity = 1, d.cut = 0, d.reach = 0;
                colour(i, p, d);
                d.tx0 = d.tx1 = d.ty0 = d.ty1 = 0;
                d.shown = true;
                continue;
            }
            view.shape(cloud, i, q, s);
            const double a = s.xx + kBlur, b = s.xy, c = s.yy + kBlur, det = a * c - b * b;
            if (!(det > 1e-12) || !std::isfinite(det)) continue;
            double opacity = cloud.opacities[i];
            if (cloud.antialiased) opacity *= std::sqrt(std::max(0.0, (s.xx * s.yy - s.xy * s.xy) / det));
            if (opacity < 1.0 / 255) continue;
            // Out to where it fades below 1/255: Mahalanobis distance sqrt(2 ln(255 opacity)) along its widest axis.
            const double mid = (a + c) / 2, widest = mid + std::sqrt(std::max(0.0, mid * mid - det));
            const double r = std::sqrt(2 * std::log(255 * opacity) * widest);
            if (!(s.x + r >= 0 && s.x - r <= w && s.y + r >= 0 && s.y - r <= h)) continue;
            // (Clamped to the picture before they are whole numbers: a huge splat's reach may be past what an int holds.)
            auto tileOf = [](double v, double size, int tiles) { return std::clamp(int(std::floor(std::clamp(v, 0.0, size) / kTile)), 0, tiles - 1); };
            d.tx0 = tileOf(s.x - r, w, tilesX), d.tx1 = tileOf(s.x + r, w, tilesX);
            d.ty0 = tileOf(s.y - r, h, tilesY), d.ty1 = tileOf(s.y + r, h, tilesY);
            colour(i, p, d);
            d.x = float(s.x), d.y = float(s.y);
            d.ia = float(c / det), d.ib = float(-b / det), d.ic = float(a / det);
            d.opacity = float(opacity);
            d.cut = float(-std::log(255.0 * double(d.opacity)));
            d.reach = float(r);
            d.depth = float(s.depth);
            d.shown = true;
            ++reached;
        }
        offeredAll += offered, projectedAll += projected, reachedAll += reached;
    });
    if (options.stats) options.stats->offered = offeredAll, options.stats->projected = projectedAll, options.stats->drawn = reachedAll;
    if (!options.points) {
        // At most kMaxEntries splats in all the tiles together (a few huge splats in a small file could otherwise ask for
        // more memory than there is): past that the farthest are left out.
        size_t entries = 0;
        for (const Drawn& d : drawn)
            if (d.shown) entries += size_t(d.tx1 - d.tx0 + 1) * size_t(d.ty1 - d.ty0 + 1);
        if (entries > kMaxEntries) {
            std::vector<uint32_t> order;
            for (size_t i = 0; i < drawn.size(); ++i)
                if (drawn[i].shown) order.push_back(uint32_t(i));
            std::sort(order.begin(), order.end(), [&](uint32_t p, uint32_t q) { return drawn[p].depth < drawn[q].depth || (drawn[p].depth == drawn[q].depth && p < q); });
            entries = 0;
            for (const uint32_t i : order) {
                Drawn& d = drawn[i];
                const size_t n = size_t(d.tx1 - d.tx0 + 1) * size_t(d.ty1 - d.ty0 + 1);
                if (entries + n > kMaxEntries) d.shown = false;
                else entries += n;
            }
        }
    }
    return drawn;
}

}  // namespace

Image renderSplats(const SplatCloud& cloud, const Mat4& place, const ModelCamera& camera, int w, int h,
                   std::vector<float>* depthOut, const SplatRenderOptions& options) {
    w = std::max(1, w), h = std::max(1, h);
    Image img(w, h);
    if (depthOut) depthOut->assign(size_t(w) * size_t(h), 0.0f);
    if (cloud.count == 0) return img;
    const int tilesX = (w + kTile - 1) / kTile, tilesY = (h + kTile - 1) / kTile;
    std::vector<Drawn> drawn = prepareSplats(cloud, place, camera, w, h, options);
    // A linear cloud's colours are blended as they are and brought to display values after.
    auto toDisplay = [&](float v) { return cloud.linearColor ? linearToSrgb(v) : v; };
    const float layer = std::clamp(options.opacity, 0.0f, 1.0f);

    if (options.points) {
        // The nearest centre in each pixel (equal depths: the first in the file), drawn whole.
        std::vector<uint32_t> nearest(size_t(w) * size_t(h), UINT32_MAX);
        size_t shown = 0;
        for (size_t i = 0; i < drawn.size(); ++i) {
            const Drawn& d = drawn[i];
            if (!d.shown) continue;
            const int x = int(std::floor(d.x)), y = int(std::floor(d.y));
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            ++shown;
            uint32_t& at = nearest[size_t(y) * size_t(w) + size_t(x)];
            if (at == UINT32_MAX || d.depth < drawn[at].depth) at = uint32_t(i);
        }
        if (options.stats) options.stats->drawn = shown;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const uint32_t at = nearest[size_t(y) * size_t(w) + size_t(x)];
                if (at == UINT32_MAX) continue;
                const Drawn& d = drawn[at];
                float* q = img.at(x, y);
                q[0] = toDisplay(std::min(1.0f, d.r)) * layer, q[1] = toDisplay(std::min(1.0f, d.g)) * layer, q[2] = toDisplay(std::min(1.0f, d.b)) * layer, q[3] = layer;
                if (depthOut) (*depthOut)[size_t(y) * size_t(w) + size_t(x)] = d.depth;
            }
        return img;
    }

    // The splats each tile holds, nearest first (equal depths in the file's order).
    std::vector<size_t> start(size_t(tilesX) * size_t(tilesY) + 1, 0);
    for (const Drawn& d : drawn)
        if (d.shown)
            for (int ty = d.ty0; ty <= d.ty1; ++ty)
                for (int tx = d.tx0; tx <= d.tx1; ++tx) ++start[size_t(ty) * size_t(tilesX) + size_t(tx) + 1];
    for (size_t t = 1; t < start.size(); ++t) start[t] += start[t - 1];
    std::vector<uint32_t> list(start.back());
    {
        std::vector<size_t> fill(start.begin(), start.end() - 1);
        for (size_t i = 0; i < drawn.size(); ++i) {
            const Drawn& d = drawn[i];
            if (!d.shown) continue;
            for (int ty = d.ty0; ty <= d.ty1; ++ty)
                for (int tx = d.tx0; tx <= d.tx1; ++tx) list[fill[size_t(ty) * size_t(tilesX) + size_t(tx)]++] = uint32_t(i);
        }
    }

    eachTask(tilesX * tilesY, options.threads, [&](int tile) {
        uint32_t* first = list.data() + start[size_t(tile)];
        uint32_t* last = list.data() + start[size_t(tile) + 1];
        std::sort(first, last, [&](uint32_t p, uint32_t q) { return drawn[p].depth < drawn[q].depth || (drawn[p].depth == drawn[q].depth && p < q); });
        const int x0 = (tile % tilesX) * kTile, y0 = (tile / tilesX) * kTile;
        for (int y = y0; y < std::min(h, y0 + kTile); ++y)
            for (int x = x0; x < std::min(w, x0 + kTile); ++x) {
                const float cx = float(x) + 0.5f, cy = float(y) + 0.5f;
                float T = 1, rgb[3] = {0, 0, 0}, weight = 0, depthSum = 0, median = -1;
                for (const uint32_t* it = first; it != last; ++it) {
                    const Drawn& d = drawn[*it];
                    const float dx = d.x - cx, dy = d.y - cy;
                    const float power = -0.5f * (d.ia * dx * dx + d.ic * dy * dy) - d.ib * dx * dy;
                    if (power > 0) continue;
                    if (power < d.cut) continue;  // (fainter than 1/255)
                    const float alpha = std::min(0.99f, d.opacity * std::exp(power));
                    const float next = T * (1 - alpha);
                    if (next < 1e-4f) break;
                    const float wgt = alpha * T;
                    rgb[0] += wgt * d.r, rgb[1] += wgt * d.g, rgb[2] += wgt * d.b;
                    weight += wgt, depthSum += wgt * d.depth;
                    if (median < 0 && next < 0.5f) median = d.depth;
                    T = next;
                }
                float* q = img.at(x, y);
                if (cloud.linearColor && T < 1) {  // (straight, to display values, and back under its coverage)
                    const float cover = 1 - T;
                    for (float& v : rgb) v = linearToSrgb(std::min(1.0f, v / cover)) * cover;
                }
                q[0] = rgb[0] * layer, q[1] = rgb[1] * layer, q[2] = rgb[2] * layer, q[3] = (1 - T) * layer;
                if (depthOut && weight > 0) (*depthOut)[size_t(y) * size_t(w) + size_t(x)] = median >= 0 ? median : depthSum / weight;
            }
    });
    return img;
}

void splatShadowDepth(const SplatCloud& cloud, const Mat4& place, const SplatRenderOptions& options, const ModelShadowView& view,
                      std::vector<float>& depth) {
    const int size = view.size;
    if (size <= 0 || depth.size() != size_t(size) * size_t(size) || cloud.count == 0) return;
    // The cloud's space into the map's (rows: right, up, forward), q = T p + o.
    const M3 R{view.right[0], view.right[1], view.right[2], view.up[0], view.up[1], view.up[2], view.forward[0], view.forward[1], view.forward[2]};
    const M3 M{place[0], place[4], place[8], place[1], place[5], place[9], place[2], place[6], place[10]};
    const M3 T = mul(R, M);
    const double d0[3] = {place[12] - view.origin[0], place[13] - view.origin[1], place[14] - view.origin[2]};
    double o[3];
    for (int r = 0; r < 3; ++r) o[r] = R[size_t(r * 3)] * d0[0] + R[size_t(r * 3 + 1)] * d0[1] + R[size_t(r * 3 + 2)] * d0[2];
    const double k = size / (2 * view.extent), half = size / 2.0;
    const std::vector<uint8_t>* keep = options.keep && options.keep->size() == cloud.count ? options.keep.get() : nullptr;
    struct Splat {
        float x, y, ia, ib, ic, opacity, cut, depth;
        int y0, y1, x0, x1;
    };
    // Each splat projected as renderSplats projects it (its covariance through the map's Jacobian, blurred), in
    // chunks, then put together in the cloud's order.
    constexpr size_t kChunk = 4096;
    const int chunks = int((cloud.count + kChunk - 1) / kChunk);
    std::vector<std::vector<Splat>> parts(static_cast<size_t>(chunks));
    eachTask(chunks, options.threads, [&](int task) {
        std::vector<Splat>& out = parts[size_t(task)];
        const size_t end = std::min(cloud.count, (size_t(task) + 1) * kChunk);
        for (size_t i = size_t(task) * kChunk; i < end; ++i) {
            const float* p = &cloud.positions[i * 3];
            if (options.crop && (p[0] < options.cropLo[0] || p[0] > options.cropHi[0] || p[1] < options.cropLo[1] ||
                                 p[1] > options.cropHi[1] || p[2] < options.cropLo[2] || p[2] > options.cropHi[2]))
                continue;
            if ((keep && !(*keep)[i]) || cloud.opacities[i] < 1.0f / 255) continue;
            double q[3];
            for (int r = 0; r < 3; ++r) q[r] = T[size_t(r * 3)] * p[0] + T[size_t(r * 3 + 1)] * p[1] + T[size_t(r * 3 + 2)] * p[2] + o[r];
            double x, y, J[2][3];
            if (view.perspective) {
                if (!(q[2] > 1e-6)) continue;
                const double u = q[0] / q[2], v = q[1] / q[2];
                x = u * k + half, y = half - v * k;
                J[0][0] = k / q[2], J[0][1] = 0, J[0][2] = -k * u / q[2];
                J[1][0] = 0, J[1][1] = -k / q[2], J[1][2] = k * v / q[2];
            } else {
                x = q[0] * k + half, y = half - q[1] * k;
                J[0][0] = k, J[0][1] = 0, J[0][2] = 0;
                J[1][0] = 0, J[1][1] = -k, J[1][2] = 0;
            }
            const M3 L = mul(T, splatAxes(cloud, i));
            const double s2[3] = {double(cloud.scales[i * 3]) * cloud.scales[i * 3], double(cloud.scales[i * 3 + 1]) * cloud.scales[i * 3 + 1],
                                  double(cloud.scales[i * 3 + 2]) * cloud.scales[i * 3 + 2]};
            double G[2][3];
            for (int r = 0; r < 2; ++r)
                for (int c = 0; c < 3; ++c) G[r][c] = J[r][0] * L[size_t(c)] + J[r][1] * L[size_t(3 + c)] + J[r][2] * L[size_t(6 + c)];
            const double xx = G[0][0] * G[0][0] * s2[0] + G[0][1] * G[0][1] * s2[1] + G[0][2] * G[0][2] * s2[2];
            const double xy = G[0][0] * G[1][0] * s2[0] + G[0][1] * G[1][1] * s2[1] + G[0][2] * G[1][2] * s2[2];
            const double yy = G[1][0] * G[1][0] * s2[0] + G[1][1] * G[1][1] * s2[1] + G[1][2] * G[1][2] * s2[2];
            const double a = xx + kBlur, b = xy, c = yy + kBlur, det = a * c - b * b;
            if (!(det > 1e-12) || !std::isfinite(det)) continue;
            double opacity = cloud.opacities[i];
            if (cloud.antialiased) opacity *= std::sqrt(std::max(0.0, (xx * yy - xy * xy) / det));
            if (opacity < 1.0 / 255) continue;
            const double mid = (a + c) / 2, widest = mid + std::sqrt(std::max(0.0, mid * mid - det));
            const double r = std::sqrt(2 * std::log(255 * opacity) * widest);
            if (!(x + r >= 0 && x - r <= size && y + r >= 0 && y - r <= size)) continue;
            Splat sp;
            sp.x = float(x), sp.y = float(y);
            sp.ia = float(c / det), sp.ib = float(-b / det), sp.ic = float(a / det);
            sp.opacity = float(opacity), sp.cut = float(-std::log(255.0 * opacity)), sp.depth = float(q[2]);
            auto at = [&](double v) { return int(std::floor(std::clamp(v, 0.0, double(size - 1)))); };
            sp.x0 = at(x - r), sp.x1 = at(x + r), sp.y0 = at(y - r), sp.y1 = at(y + r);
            out.push_back(sp);
        }
    });
    std::vector<Splat> all;
    for (std::vector<Splat>& part : parts) all.insert(all.end(), part.begin(), part.end());
    parts.clear();
    std::vector<uint32_t> order(all.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = uint32_t(i);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t p, uint32_t q) { return all[p].depth < all[q].depth; });
    // At most 64 maps' worth of texels looked at in all (large or many splats each reaching across much of the map
    // could otherwise ask for tens of billions a frame): the nearest kept, those beyond left out of the map.
    {
        const uint64_t kMaxShadowTexels = kShadowMapsOfWork * uint64_t(size) * uint64_t(size);
        uint64_t texels = 0;
        size_t kept = 0;
        for (; kept < order.size(); ++kept) {
            const Splat& sp = all[order[kept]];
            texels += uint64_t(sp.x1 - sp.x0 + 1) * uint64_t(sp.y1 - sp.y0 + 1);
            if (texels > kMaxShadowTexels) break;
        }
        order.resize(kept);
    }
    // In bands of 64 rows, each its splats nearest first: each texel covered front to back until half of it is (a row
    // all covered, or a band, is not looked at again).
    constexpr int kBand = 64;
    const int bands = (size + kBand - 1) / kBand;
    std::vector<std::vector<uint32_t>> inBand(static_cast<size_t>(bands));
    for (const uint32_t i : order)
        for (int b = all[i].y0 / kBand; b <= all[i].y1 / kBand; ++b) inBand[size_t(b)].push_back(i);
    eachTask(bands, options.threads, [&](int b) {
        const int y0 = b * kBand, y1 = std::min(size, y0 + kBand);
        std::vector<float> left(size_t(y1 - y0) * size_t(size), 1.0f);  // (uncovered)
        std::vector<int> open(size_t(y1 - y0), size);                   // (each row's texels not yet half covered)
        int64_t openInBand = int64_t(y1 - y0) * size;
        for (const uint32_t i : inBand[size_t(b)]) {
            if (openInBand == 0) break;
            const Splat& sp = all[i];
            for (int y = std::max(y0, sp.y0); y <= std::min(y1 - 1, sp.y1); ++y) {
                if (open[size_t(y - y0)] == 0) continue;
                for (int x = sp.x0; x <= sp.x1; ++x) {
                    float& T = left[size_t(y - y0) * size_t(size) + size_t(x)];
                    if (T < 0.5f) continue;  // (already half covered)
                    const float dx = sp.x - (float(x) + 0.5f), dy = sp.y - (float(y) + 0.5f);
                    const float power = -0.5f * (sp.ia * dx * dx + sp.ic * dy * dy) - sp.ib * dx * dy;
                    if (power > 0 || power < sp.cut) continue;
                    T *= 1 - std::min(0.99f, sp.opacity * std::exp(power));
                    if (T < 0.5f) {
                        float& z = depth[size_t(y) * size_t(size) + size_t(x)];
                        z = std::min(z, sp.depth);
                        --open[size_t(y - y0)];
                        --openInBand;
                    }
                }
            }
        }
    });
}

size_t splatsForBlending(const SplatCloud& cloud, const Mat4& place, const ModelCamera& camera, int w, int h, const SplatRenderOptions& options,
                         std::vector<float>& records, std::vector<float>& depths, std::vector<int32_t>* tiles) {
    records.clear(), depths.clear();
    if (tiles) tiles->clear();
    w = std::max(1, w), h = std::max(1, h);
    if (cloud.count == 0) return 0;
    const std::vector<Drawn> drawn = prepareSplats(cloud, place, camera, w, h, options);
    size_t n = 0;
    for (const Drawn& d : drawn) n += d.shown;
    records.reserve(n * 12), depths.reserve(n);
    const float layer = std::clamp(options.opacity, 0.0f, 1.0f);
    auto toDisplay = [&](float v) { return cloud.linearColor ? linearToSrgb(v) : v; };
    size_t shown = 0;
    for (const Drawn& d : drawn) {
        if (!d.shown) continue;
        if (options.points) {
            // (only those whose pixel is on the picture, already as they are drawn: whole, in display values)
            const double x = std::floor(double(d.x)), y = std::floor(double(d.y));
            if (!(x >= 0 && y >= 0 && x < w && y < h)) continue;
            ++shown;
            records.insert(records.end(), {d.x, d.y, 0, 0, 0, 0, 0, 0, toDisplay(std::min(1.0f, d.r)) * layer, toDisplay(std::min(1.0f, d.g)) * layer,
                                           toDisplay(std::min(1.0f, d.b)) * layer, layer});
        } else {
            records.insert(records.end(), {d.x, d.y, d.reach, d.opacity, d.ia, d.ib, d.ic, d.cut, d.r, d.g, d.b, 0});
            if (tiles) tiles->insert(tiles->end(), {d.tx0, d.ty0, d.tx1, d.ty1});
        }
        depths.push_back(d.depth);
    }
    if (options.points && options.stats) options.stats->drawn = shown;
    return depths.size();
}

namespace {

// Each offered splat's centre on the picture handed to `inside`; one byte a splat.
std::vector<uint8_t> splatsWhere(const SplatCloud& cloud, const Mat4& place, const ModelCamera& camera, const std::vector<uint8_t>* keep,
                                 const std::function<bool(double, double)>& inside) {
    std::vector<uint8_t> set(cloud.count, 0);
    if (keep && keep->size() != cloud.count) keep = nullptr;
    const View view(place, camera);
    constexpr size_t kChunk = 4096;
    eachTask(int((cloud.count + kChunk - 1) / kChunk), 0, [&](int task) {
        const size_t end = std::min(cloud.count, (size_t(task) + 1) * kChunk);
        for (size_t i = size_t(task) * kChunk; i < end; ++i) {
            if (keep && !(*keep)[i]) continue;
            ProjectedSplat s;
            double q[3];
            if (view.centre(cloud, i, q, s) && std::isfinite(s.x) && std::isfinite(s.y) && inside(s.x, s.y)) set[i] = 1;
        }
    });
    return set;
}

}  // namespace

std::vector<uint8_t> splatsInOutline(const SplatCloud& cloud, const Mat4& place, const ModelCamera& camera,
                                     const std::vector<std::array<double, 2>>& polygon, const std::vector<uint8_t>* keep) {
    if (polygon.size() < 3) return std::vector<uint8_t>(cloud.count, 0);
    double lo[2] = {polygon[0][0], polygon[0][1]}, hi[2] = {lo[0], lo[1]};
    for (const auto& p : polygon)
        for (size_t k = 0; k < 2; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    return splatsWhere(cloud, place, camera, keep, [&](double x, double y) {
        if (x < lo[0] || x > hi[0] || y < lo[1] || y > hi[1]) return false;
        bool in = false;  // crossings of the ray to the right
        for (size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
            const auto& a = polygon[i];
            const auto& b = polygon[j];
            if ((a[1] > y) != (b[1] > y) && x < (b[0] - a[0]) * (y - a[1]) / (b[1] - a[1]) + a[0]) in = !in;
        }
        return in;
    });
}

std::vector<uint8_t> splatsUnderBrush(const SplatCloud& cloud, const Mat4& place, const ModelCamera& camera,
                                      const std::vector<std::array<double, 2>>& points, double radius, const std::vector<uint8_t>* keep) {
    if (points.empty() || !(radius > 0)) return std::vector<uint8_t>(cloud.count, 0);
    double lo[2] = {points[0][0], points[0][1]}, hi[2] = {lo[0], lo[1]};
    for (const auto& p : points)
        for (size_t k = 0; k < 2; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    const double r2 = radius * radius;
    return splatsWhere(cloud, place, camera, keep, [&](double x, double y) {
        if (x < lo[0] - radius || x > hi[0] + radius || y < lo[1] - radius || y > hi[1] + radius) return false;
        if (points.size() == 1) return (x - points[0][0]) * (x - points[0][0]) + (y - points[0][1]) * (y - points[0][1]) <= r2;
        for (size_t i = 0; i + 1 < points.size(); ++i) {
            const double ax = points[i][0], ay = points[i][1], dx = points[i + 1][0] - ax, dy = points[i + 1][1] - ay;
            const double len = dx * dx + dy * dy, t = len > 0 ? std::clamp(((x - ax) * dx + (y - ay) * dy) / len, 0.0, 1.0) : 0.0;
            const double ex = x - (ax + t * dx), ey = y - (ay + t * dy);
            if (ex * ex + ey * ey <= r2) return true;
        }
        return false;
    });
}

}  // namespace montage
