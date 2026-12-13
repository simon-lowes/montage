#include "VolumeMask.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "Processing.h"
#include "core/ColorGroups.h"
#include "media/DepthMap.h"

namespace montage {

namespace {

thread_local VolumePassContext tPasses;

constexpr double kPi = 3.14159265358979323846;

double smooth(double k) {
    k = std::clamp(k, 0.0, 1.0);
    return k * k * (3 - 2 * k);
}

// Improved gradient noise (Perlin's 2002 form), its permutation from a fixed generator so every machine gives the same.
const std::array<uint8_t, 512>& permutation() {
    static const std::array<uint8_t, 512> table = [] {
        std::array<uint8_t, 256> p{};
        for (int i = 0; i < 256; ++i) p[size_t(i)] = uint8_t(i);
        uint32_t state = 0x6d2b79f5u;
        for (int i = 255; i > 0; --i) {
            state ^= state << 13, state ^= state >> 17, state ^= state << 5;
            std::swap(p[size_t(i)], p[size_t(state % uint32_t(i + 1))]);
        }
        std::array<uint8_t, 512> out{};
        for (int i = 0; i < 512; ++i) out[size_t(i)] = p[size_t(i & 255)];
        return out;
    }();
    return table;
}

double fade(double t) { return t * t * t * (t * (t * 6 - 15) + 10); }
double grad(int hash, double x, double y, double z) {
    const int h = hash & 15;
    const double u = h < 8 ? x : y, v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
    return ((h & 1) ? -u : u) + ((h & 2) ? -v : v);
}
// -1..1 (about).
double gradientNoise(double x, double y, double z) {
    const auto& p = permutation();
    const double fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const int X = int(int64_t(fx) & 255), Y = int(int64_t(fy) & 255), Z = int(int64_t(fz) & 255);
    x -= fx, y -= fy, z -= fz;
    const double u = fade(x), v = fade(y), w = fade(z);
    const int A = p[size_t(X)] + Y, AA = p[size_t(A)] + Z, AB = p[size_t(A + 1)] + Z;
    const int B = p[size_t(X + 1)] + Y, BA = p[size_t(B)] + Z, BB = p[size_t(B + 1)] + Z;
    auto lerp = [](double t, double a, double b) { return a + t * (b - a); };
    return lerp(w,
                lerp(v, lerp(u, grad(p[size_t(AA)], x, y, z), grad(p[size_t(BA)], x - 1, y, z)),
                     lerp(u, grad(p[size_t(AB)], x, y - 1, z), grad(p[size_t(BB)], x - 1, y - 1, z))),
                lerp(v, lerp(u, grad(p[size_t(AA + 1)], x, y, z - 1), grad(p[size_t(BA + 1)], x - 1, y, z - 1)),
                     lerp(u, grad(p[size_t(AB + 1)], x, y - 1, z - 1), grad(p[size_t(BB + 1)], x - 1, y - 1, z - 1))));
}
// Three octaves, 0..1.
double noiseField(double x, double y, double z) {
    double sum = 0, amp = 1, norm = 0;
    for (int o = 0; o < 3; ++o) {
        sum += amp * gradientNoise(x, y, z);
        norm += amp;
        x *= 2.03, y *= 2.03, z *= 2.03;
        amp *= 0.5;
    }
    return std::clamp(0.5 + 0.5 * sum / norm, 0.0, 1.0);
}

}  // namespace

const VolumePassContext& currentVolumePasses() { return tPasses; }
VolumePassScope::VolumePassScope(VolumePassContext context) : previous_(std::move(tPasses)) { tPasses = std::move(context); }
VolumePassScope::~VolumePassScope() { tPasses = std::move(previous_); }

bool hasVolumeMask(const Effect& e, FrameTime t) { return e.p("mask.volume", t) > 0.5; }

bool volumeMaskReadsTrack(const Effect& e, FrameTime t, int* v) {
    if (!hasVolumeMask(e, t) || std::lround(e.p("mask.volume_source", t, 0)) == 2) return false;
    if (v) *v = int(std::lround(e.p("mask.volume_track", t, 0)));
    return true;
}

bool volumeMaskNeedsDepth(const Effect& e, FrameTime t) { return hasVolumeMask(e, t) && std::lround(e.p("mask.volume_source", t, 0)) == 2; }

int volumePassTrack(const Sequence& seq, const Clip& c, int v) {
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti)
        for (const Clip& x : seq.videoTracks[ti].clips)
            if (&x == &c || (c.id && x.id == c.id)) {
                const int m = v <= 0 ? int(ti) + 1 : v - 1;
                return m >= 0 && m < int(seq.videoTracks.size()) && m != int(ti) ? m : -1;
            }
    return -1;
}

std::vector<int> volumePassTracks(const Sequence& seq, const Clip& c, FrameTime t, bool hiddenOnly) {
    const FrameTime lt = t - c.start;
    std::vector<int> out;
    auto look = [&](const Effect& e) {
        int v = 0;
        if (!e.enabled || !volumeMaskReadsTrack(e, lt, &v) || (hiddenOnly && e.p("mask.volume_hide", lt, 1) <= 0.5)) return;
        if (const int m = volumePassTrack(seq, c, v); m >= 0 && std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
    };
    for (const Effect* e : gradeChain(seq, c)) look(*e);
    for (const CompositeNode& n : c.composite.nodes)
        if (n.enabled)
            for (const Effect& e : n.effects) look(e);
    return out;
}

VolumeShape volumeShapeOf(const Effect& e, FrameTime t) {
    VolumeShape s;
    s.kind = int(std::clamp<long>(std::lround(e.p("mask.volume_shape", t, 0)), 0, 2));
    s.cx = e.p("mask.volume_x", t, 0), s.cy = e.p("mask.volume_y", t, 0), s.cz = e.p("mask.volume_z", t, 10);
    s.radius = std::max(0.0, e.p("mask.volume_radius", t, 2));
    s.w = std::max(0.0, e.p("mask.volume_w", t, 4)), s.h = std::max(0.0, e.p("mask.volume_h", t, 4)), s.d = std::max(0.0, e.p("mask.volume_d", t, 4));
    s.rx = e.p("mask.volume_rx", t, 0), s.ry = e.p("mask.volume_ry", t, 0), s.rz = e.p("mask.volume_rz", t, 0);
    s.soft = std::max(0.0, e.p("mask.volume_soft", t, 0.5));
    s.scale = std::max(1e-6, e.p("mask.volume_scale", t, 1));
    s.threshold = std::clamp(e.p("mask.volume_threshold", t, 50) / 100, 0.0, 1.0);
    s.evolution = e.p("mask.volume_evolution", t, 0);
    return s;
}

double volumeFieldAt(const VolumeShape& s, double x, double y, double z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return 0;
    // How far outside the surface the point is (in the units the softness is in), at most 0 inside.
    double out = 0, soft = s.soft;
    const double dx = x - s.cx, dy = y - s.cy, dz = z - s.cz;
    if (s.kind == 0) {
        out = std::sqrt(dx * dx + dy * dy + dz * dz) - s.radius;
    } else if (s.kind == 1) {
        // Into the box's own axes: its turns undone, last first (Z, then Y, then X).
        double p[3] = {dx, dy, dz};
        auto turn = [&](int a, int b, double degrees) {
            const double r = -degrees * kPi / 180, c = std::cos(r), sn = std::sin(r);
            const double u = p[a] * c - p[b] * sn, v = p[a] * sn + p[b] * c;
            p[a] = u, p[b] = v;
        };
        turn(0, 1, s.rz);
        turn(2, 0, s.ry);
        turn(1, 2, s.rx);
        const double q[3] = {std::fabs(p[0]) - s.w / 2, std::fabs(p[1]) - s.h / 2, std::fabs(p[2]) - s.d / 2};
        const double ox = std::max(q[0], 0.0), oy = std::max(q[1], 0.0), oz = std::max(q[2], 0.0);
        out = std::sqrt(ox * ox + oy * oy + oz * oz) + std::min(std::max({q[0], q[1], q[2]}), 0.0);
    } else {
        const double n = noiseField(dx / s.scale, dy / s.scale, dz / s.scale + s.evolution);
        out = s.threshold - n;
        soft = s.soft / s.scale;
    }
    if (out <= 0) return 1;
    if (soft <= 0) return 0;
    return smooth(1 - out / soft);
}

void unprojectPixel(double x, double y, int w, int h, double fovDegrees, double z, double out[3]) {
    const double f = (w / 2.0) / std::tan(std::clamp(fovDegrees, 0.01, 179.0) * kPi / 360);
    out[0] = (x - w / 2.0) / f * z;
    out[1] = -(y - h / 2.0) / f * z;
    out[2] = z;
}

std::vector<float> volumeMaskField(const Effect& e, FrameTime t, int w, int h) {
    std::vector<float> field(size_t(std::max(0, w)) * size_t(std::max(0, h)), 0.0f);
    if (field.empty() || !hasVolumeMask(e, t)) return field;
    const VolumeShape shape = volumeShapeOf(e, t);
    const int source = int(std::lround(e.p("mask.volume_source", t, 0)));
    const int map = int(std::lround(e.p("mask.volume_map", t, 0)));
    const double near = e.p("mask.volume_near", t, 1), far = e.p("mask.volume_far", t, 100);
    const double fov = e.p("mask.volume_fov", t, 50);
    auto toDepth = [&](double v) {
        return map == 0 ? v : map == 1 ? far + (near - far) * std::clamp(v, 0.0, 1.0) : near + (far - near) * std::clamp(v, 0.0, 1.0);
    };
    if (source == 2) {
        // The estimated depth: 0 far .. 1 near, between the far and near distances.
        const DepthMap* depth = currentDepth();
        if (!depth || depth->empty()) return field;
        const std::vector<float> d = depth->resized(w, h);
        parallelRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t i = size_t(y) * size_t(w) + size_t(x);
                    double pt[3];
                    unprojectPixel(x + 0.5, y + 0.5, w, h, fov, far + (near - far) * std::clamp(double(d[i]), 0.0, 1.0), pt);
                    field[i] = float(volumeFieldAt(shape, pt[0], pt[1], pt[2]));
                }
        });
        return field;
    }
    const VolumePassContext& ctx = currentVolumePasses();
    const std::shared_ptr<const Image> pass = ctx.pass ? ctx.pass(int(std::lround(e.p("mask.volume_track", t, 0)))) : nullptr;
    if (!pass || pass->empty()) return field;
    const Image& img = *pass;
    // The pass at each pixel's centre (bilinear where the sizes differ, as a plate is brought to the picture's size),
    // its colour taken out of its alpha; nothing where it is transparent.
    const double sx = double(img.width) / w, sy = double(img.height) / h;
    const bool same = img.width == w && img.height == h;
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                double v[4] = {0, 0, 0, 0};
                if (same) {
                    const float* q = img.at(x, y);
                    for (int k = 0; k < 4; ++k) v[k] = q[k];
                } else {
                    const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, double(img.height - 1));
                    const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, double(img.width - 1));
                    const int i0 = int(fx), j0 = int(fy), i1 = std::min(i0 + 1, img.width - 1), j1 = std::min(j0 + 1, img.height - 1);
                    const double a = fx - i0, b = fy - j0;
                    for (int k = 0; k < 4; ++k)
                        v[k] = (img.at(i0, j0)[k] * (1 - a) + img.at(i1, j0)[k] * a) * (1 - b) + (img.at(i0, j1)[k] * (1 - a) + img.at(i1, j1)[k] * a) * b;
                }
                if (!(v[3] > 0)) continue;
                for (int k = 0; k < 3; ++k) v[k] /= v[3];
                double pt[3] = {v[0], v[1], v[2]};
                if (source == 0) unprojectPixel(x + 0.5, y + 0.5, w, h, fov, toDepth(v[0]), pt);
                field[size_t(y) * size_t(w) + size_t(x)] = float(volumeFieldAt(shape, pt[0], pt[1], pt[2]));
            }
    });
    return field;
}

}  // namespace montage
