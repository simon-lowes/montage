#include "ModelRender.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>

namespace montage {

namespace {

constexpr int kSamples = 2;          // each way, a pixel
constexpr int kBand = 16;            // output rows drawn together
constexpr double kPi = 3.14159265358979323846;

using V3 = std::array<double, 3>;
V3 operator+(const V3& a, const V3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
V3 operator-(const V3& a, const V3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
V3 operator*(const V3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V3 cross(const V3& a, const V3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
V3 unit(const V3& a) {
    const double l = std::sqrt(dot(a, a));
    return l > 1e-300 ? a * (1 / l) : V3{0, 0, 1};
}
double luma(const float* c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }

// Runs fn(band) for bands [0, n): on the worker pool, or here alone.
void eachBand(int n, bool serial, const std::function<void(int)>& fn) {
    if (serial) {
        for (int b = 0; b < n; ++b) fn(b);
        return;
    }
    parallelRows(n, [&](int b0, int b1) {
        for (int b = b0; b < b1; ++b) fn(b);
    });
}

// Pixel rows and columns from coordinates that may lie far off the picture (kept within int's range).
int pixelFloor(double v) { return int(std::floor(std::clamp(v, -1e8, 1e8))); }
int pixelCeil(double v) { return int(std::ceil(std::clamp(v, -1e8, 1e8))); }

// ---- Textures ------------------------------------------------------------------------------------------------------

double wrapCoord(double t, ModelTexture::Wrap w) {
    if (w == ModelTexture::Wrap::Clamp) return std::clamp(t, 0.0, 1.0);
    if (w == ModelTexture::Wrap::Mirror) {
        const double f = t - 2 * std::floor(t / 2);
        return f > 1 ? 2 - f : f;
    }
    return t - std::floor(t);
}

void bilinear(const ModelTexture& tex, int level, double u, double v, float* out) {
    const ModelTexture::Level& l = tex.levels[size_t(level)];
    u = wrapCoord(u, tex.wrapS) * l.width - 0.5;
    v = wrapCoord(v, tex.wrapT) * l.height - 0.5;
    const double fu = std::floor(u), fv = std::floor(v);
    const double au = u - fu, av = v - fv;
    auto texel = [&](int x, int y) {
        if (tex.wrapS == ModelTexture::Wrap::Repeat) x = ((x % l.width) + l.width) % l.width;
        else x = std::clamp(x, 0, l.width - 1);
        if (tex.wrapT == ModelTexture::Wrap::Repeat) y = ((y % l.height) + l.height) % l.height;
        else y = std::clamp(y, 0, l.height - 1);
        return (size_t(y) * size_t(l.width) + size_t(x)) * 4;
    };
    const int x0 = int(fu), y0 = int(fv);
    const size_t a = texel(x0, y0), b = texel(x0 + 1, y0), c = texel(x0, y0 + 1), d = texel(x0 + 1, y0 + 1);
    if (!l.rgbaLinear.empty()) {
        const float* q = l.rgbaLinear.data();
        for (int k = 0; k < 4; ++k)
            out[k] = float((q[a + size_t(k)] * (1 - au) + q[b + size_t(k)] * au) * (1 - av) + (q[c + size_t(k)] * (1 - au) + q[d + size_t(k)] * au) * av);
        return;
    }
    const uint8_t* q = l.rgba.data();
    for (int k = 0; k < 4; ++k)
        out[k] = float((tex.linear(q[a + size_t(k)], k) * (1 - au) + tex.linear(q[b + size_t(k)], k) * au) * (1 - av) +
                       (tex.linear(q[c + size_t(k)], k) * (1 - au) + tex.linear(q[d + size_t(k)], k) * au) * av);
}

// The texture over a pixel's footprint (its uv derivatives across one pixel each way): mip level from the footprint's
// shorter axis, up to 8 trilinear taps along its longer one.
void sampleTexture(const ModelTexture& tex, double u, double v, double dux, double dvx, double duy, double dvy, float* out) {
    if (tex.levels.empty()) {
        out[0] = out[1] = out[2] = out[3] = 1;
        return;
    }
    const double W = tex.levels[0].width, H = tex.levels[0].height;
    double lx = std::hypot(dux * W, dvx * H), ly = std::hypot(duy * W, dvy * H);
    if (!std::isfinite(lx) || !std::isfinite(ly)) lx = ly = 1e9, dux = dvx = duy = dvy = 0;  // (towards the horizon: the coarsest)
    const double major = std::max(lx, ly), minor = std::min(lx, ly);
    const int taps = std::clamp(int(std::ceil(major / std::max(minor, 1e-9))), 1, 8);
    const double lod = std::clamp(std::log2(std::max({minor, major / 8, 1e-9})), 0.0, double(tex.levels.size() - 1));
    const int l0 = int(std::floor(lod));
    const int l1 = std::min(int(tex.levels.size()) - 1, l0 + 1);
    const float f = float(lod - l0);
    const double au = lx >= ly ? dux : duy, av = lx >= ly ? dvx : dvy;
    float sum[4] = {0, 0, 0, 0};
    for (int i = 0; i < taps; ++i) {
        const double s = taps > 1 ? (i + 0.5) / taps - 0.5 : 0;
        float a[4], b[4];
        bilinear(tex, l0, u + au * s, v + av * s, a);
        if (l1 != l0 && f > 0) bilinear(tex, l1, u + au * s, v + av * s, b);
        else std::copy(a, a + 4, b);
        for (int k = 0; k < 4; ++k) sum[k] += a[k] + (b[k] - a[k]) * f;
    }
    for (int k = 0; k < 4; ++k) out[k] = sum[k] / float(taps);
}

// ---- Environment ---------------------------------------------------------------------------------------------------

// A direction's place in a latitude-longitude picture (0..1 each way).
void directionToLatLong(const V3& d, double rotation, double& u, double& v) {
    const double c = std::cos(rotation), s = std::sin(rotation);
    const V3 r{c * d[0] - s * d[2], d[1], s * d[0] + c * d[2]};  // (turned back by the rotation)
    u = 0.5 + std::atan2(r[0], -r[2]) / (2 * kPi);
    v = std::acos(std::clamp(r[1], -1.0, 1.0)) / kPi;
}
V3 latLongToDirection(double u, double v) {
    const double phi = (u - 0.5) * 2 * kPi, theta = v * kPi;
    return {std::sin(theta) * std::sin(phi), std::cos(theta), -std::sin(theta) * std::cos(phi)};
}

}  // namespace

struct ModelEnvironment::Prepared {
    std::array<std::array<double, 3>, 9> sh{};  // radiance's spherical harmonics (bands 0 to 2)
    // Copies of the picture blurred for roughness 0, 0.2 ... 1, smaller as they blur.
    struct Map {
        int w = 0, h = 0;
        std::vector<float> rgb;
    };
    std::array<Map, 6> maps;
};

namespace {

void lookup(const ModelEnvironment::Prepared::Map& m, double u, double v, float* out) {
    double x = (u - std::floor(u)) * m.w - 0.5, y = std::clamp(v, 0.0, 1.0) * m.h - 0.5;
    const double fx = std::floor(x), fy = std::floor(y), ax = x - fx, ay = y - fy;
    auto at = [&](int px, int py) {
        px = ((px % m.w) + m.w) % m.w;
        py = std::clamp(py, 0, m.h - 1);
        return m.rgb.data() + (size_t(py) * size_t(m.w) + size_t(px)) * 3;
    };
    const float *a = at(int(fx), int(fy)), *b = at(int(fx) + 1, int(fy)), *c = at(int(fx), int(fy) + 1), *d = at(int(fx) + 1, int(fy) + 1);
    for (int k = 0; k < 3; ++k) out[k] = float((a[k] * (1 - ax) + b[k] * ax) * (1 - ay) + (c[k] * (1 - ax) + d[k] * ax) * ay);
}

ModelEnvironment::Prepared::Map shrink(const ModelEnvironment& e, int w, int h) {
    ModelEnvironment::Prepared::Map m;
    m.w = w, m.h = h;
    m.rgb.assign(size_t(w) * size_t(h) * 3, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int x0 = int(int64_t(x) * e.width / w), x1 = std::max(x0 + 1, int(int64_t(x + 1) * e.width / w));
            const int y0 = int(int64_t(y) * e.height / h), y1 = std::max(y0 + 1, int(int64_t(y + 1) * e.height / h));
            double s[3] = {0, 0, 0};
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx)
                    for (int k = 0; k < 3; ++k) s[k] += e.rgb[(size_t(sy) * size_t(e.width) + size_t(sx)) * 3 + size_t(k)];
            const double n = double(x1 - x0) * (y1 - y0);
            for (int k = 0; k < 3; ++k) m.rgb[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(k)] = float(s[k] / n);
        }
    return m;
}

// (Null for a picture with too few pixels. Worked out with no lock held: two threads may both work it out the first
// time, the first kept.)
std::shared_ptr<const ModelEnvironment::Prepared> prepare(const ModelEnvironment& e, bool serial) {
    static std::mutex m;
    {
        std::lock_guard lock(m);
        if (e.prepared) return e.prepared;
    }
    if (e.width <= 0 || e.height <= 0 || e.rgb.size() < size_t(e.width) * size_t(e.height) * 3) return nullptr;
    auto p = std::make_shared<ModelEnvironment::Prepared>();
    // Harmonics from a 128 x 64 copy, each texel by its solid angle.
    const ModelEnvironment::Prepared::Map base = shrink(e, std::min(e.width, 256), std::min(e.height, 128));
    const ModelEnvironment::Prepared::Map small = shrink(e, 128, 64);
    for (int y = 0; y < small.h; ++y)
        for (int x = 0; x < small.w; ++x) {
            const double v = (y + 0.5) / small.h, u = (x + 0.5) / small.w;
            const V3 d = latLongToDirection(u, v);
            const double dw = (2 * kPi / small.w) * (kPi / small.h) * std::sin(v * kPi);
            const double b[9] = {0.282095, 0.488603 * d[1], 0.488603 * d[2], 0.488603 * d[0], 1.092548 * d[0] * d[1],
                                 1.092548 * d[1] * d[2], 0.315392 * (3 * d[2] * d[2] - 1), 1.092548 * d[0] * d[2], 0.546274 * (d[0] * d[0] - d[1] * d[1])};
            const float* c = small.rgb.data() + (size_t(y) * size_t(small.w) + size_t(x)) * 3;
            for (int i = 0; i < 9; ++i)
                for (int k = 0; k < 3; ++k) p->sh[size_t(i)][size_t(k)] += c[k] * b[i] * dw;
        }
    // Reflections: each rougher copy averages the 128 x 64 copy over a lobe like GGX's (a Phong lobe of the same
    // width), for its own directions at 64 x 32.
    p->maps[0] = base;
    std::vector<V3> dirs(size_t(small.w) * size_t(small.h));
    std::vector<double> solid(dirs.size());
    for (int y = 0; y < small.h; ++y)
        for (int x = 0; x < small.w; ++x) {
            dirs[size_t(y) * size_t(small.w) + size_t(x)] = latLongToDirection((x + 0.5) / small.w, (y + 0.5) / small.h);
            solid[size_t(y) * size_t(small.w) + size_t(x)] = std::sin((y + 0.5) / small.h * kPi);
        }
    for (int level = 1; level < 6; ++level) {
        const double r = level / 5.0, a = std::max(1e-3, r * r);
        const double power = std::max(0.0, 2 / (a * a) - 2);
        ModelEnvironment::Prepared::Map& out = p->maps[size_t(level)];
        out.w = 64, out.h = 32;
        out.rgb.assign(size_t(out.w) * size_t(out.h) * 3, 0);
        auto rows = [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < out.w; ++x) {
                    const V3 n = latLongToDirection((x + 0.5) / out.w, (y + 0.5) / out.h);
                    double s[3] = {0, 0, 0}, wsum = 0;
                    for (size_t i = 0; i < dirs.size(); ++i) {
                        const double c = dot(n, dirs[i]);
                        if (c <= 0) continue;
                        const double w = std::pow(c, power) * solid[i];
                        if (w < 1e-12) continue;
                        wsum += w;
                        for (int k = 0; k < 3; ++k) s[k] += w * small.rgb[i * 3 + size_t(k)];
                    }
                    for (int k = 0; k < 3; ++k) out.rgb[(size_t(y) * size_t(out.w) + size_t(x)) * 3 + size_t(k)] = float(wsum > 0 ? s[k] / wsum : 0);
                }
        };
        if (serial) rows(0, out.h);
        else parallelRows(out.h, rows);
    }
    std::lock_guard lock(m);
    if (!e.prepared) e.prepared = p;
    return e.prepared;
}

// Irradiance from the harmonics (Ramamoorthi and Hanrahan's cosine convolution), divided by pi: the radiance a white
// diffuse face facing `n` gives back.
void diffuseLight(const ModelEnvironment::Prepared& p, const V3& d, double rotation, float* out) {
    const double c = std::cos(rotation), sn = std::sin(rotation);
    const V3 n{c * d[0] - sn * d[2], d[1], sn * d[0] + c * d[2]};  // (turned back by the rotation)
    const double A[9] = {kPi, 2 * kPi / 3, 2 * kPi / 3, 2 * kPi / 3, kPi / 4, kPi / 4, kPi / 4, kPi / 4, kPi / 4};
    const double b[9] = {0.282095, 0.488603 * n[1], 0.488603 * n[2], 0.488603 * n[0], 1.092548 * n[0] * n[1],
                         1.092548 * n[1] * n[2], 0.315392 * (3 * n[2] * n[2] - 1), 1.092548 * n[0] * n[2], 0.546274 * (n[0] * n[0] - n[1] * n[1])};
    for (int k = 0; k < 3; ++k) {
        double e = 0;
        for (int i = 0; i < 9; ++i) e += A[i] * p.sh[size_t(i)][size_t(k)] * b[i];
        out[k] = float(std::max(0.0, e) / kPi);
    }
}

void reflectedLight(const ModelEnvironment::Prepared& p, const V3& r, double roughness, double rotation, float* out) {
    double u, v;
    directionToLatLong(r, rotation, u, v);
    const double l = std::clamp(roughness, 0.0, 1.0) * 5;
    const int l0 = std::min(4, int(std::floor(l)));
    const double f = l - l0;
    float a[3], b[3];
    lookup(p.maps[size_t(l0)], u, v, a);
    lookup(p.maps[size_t(l0 + 1)], u, v, b);
    for (int k = 0; k < 3; ++k) out[k] = float(a[k] + (b[k] - a[k]) * f);
}

// The split-sum's scale and bias on F0 for reflected light (Karis's fit to the GGX integral).
void environmentBrdf(double roughness, double NdotV, double& A, double& B) {
    const double r0 = roughness * -1 + 1, r1 = roughness * -0.0275 + 0.0425, r2 = roughness * -0.572 + 1.04, r3 = roughness * 0.022 - 0.04;
    const double a004 = std::min(r0 * r0, std::exp2(-9.28 * NdotV)) * r0 + r1;
    A = a004 * -1.04 + r2;
    B = a004 * 1.04 + r3;
}

// ---- Open physically based surfaces (media/OpenPbr.h) --------------------------------------------------------------

// GGX's distribution times the height-correlated Smith visibility, D G / (4 NdotL NdotV), at roughness `rough` (its
// alpha the square of it).
double ggxLobe(double NdotH, double NdotL, double NdotV, double rough) {
    const double a = rough * rough, a2 = a * a;
    const double dd = NdotH * NdotH * (a2 - 1) + 1;
    const double D = a2 / (kPi * dd * dd);
    const double Vis = 0.5 / (NdotL * std::sqrt(NdotV * NdotV * (1 - a2) + a2) + NdotV * std::sqrt(NdotL * NdotL * (1 - a2) + a2));
    return D * Vis;
}

// The share a smooth boundary into a dielectric of relative index `eta` reflects of unpolarised light arriving at
// angle cosine `c` (Fresnel's equations; 1 past the critical angle).
double dielectricFresnel(double c, double eta) {
    c = std::clamp(c, 0.0, 1.0);
    const double g2 = eta * eta - 1 + c * c;
    if (g2 <= 0) return 1;
    const double g = std::sqrt(g2), a = (g - c) / (g + c), b = (c * (g + c) - 1) / (c * (g - c) + 1);
    return 0.5 * a * a * (1 + b * b);
}

// Hammersley's points: the k-th of n.
double radicalInverse(uint32_t bits) {
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    bits = ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
    return bits * 2.3283064365386963e-10;
}

// How much of the light from all round the GGX lobe sends back towards the eye (its directional albedo), integrated
// once, at 33 cosines of the eye's angle by 33 roughnesses (0 to 1, both), read between them: for a metal, with a
// reflectance F0 + (1 - F0)(1 - c)^5 - a c (1 - c)^6 at c = VdotH (Schlick's, less F82's tint), it is F0 A + B - a C;
// for a dielectric, by Fresnel's equations, at 17 reflectances straight on (their square roots evenly from 0 to 1).
struct AlbedoTable {
    static constexpr int kN = 33, kF = 17;
    float a[kN][kN], b[kN][kN], c[kN][kN];  // [roughness][cosine]
    float d[kF][kN][kN];                    // [root of the reflectance][roughness][cosine]
};
const AlbedoTable& albedoTable() {
    static const AlbedoTable table = [] {
        auto t = std::make_unique<AlbedoTable>();
        constexpr int kRays = 512;
        for (int j = 0; j < AlbedoTable::kN; ++j) {
            const double rough = double(j) / (AlbedoTable::kN - 1), a2 = std::pow(rough, 4);
            for (int i = 0; i < AlbedoTable::kN; ++i) {
                const double mu = std::max(double(i) / (AlbedoTable::kN - 1), 1.0 / 128);
                const V3 V{std::sqrt(1 - mu * mu), 0, mu};
                double A = 0, B = 0, C = 0, Dd[AlbedoTable::kF] = {};
                for (int k = 0; k < kRays; ++k) {
                    // (the half-way vectors drawn as GGX's distribution has them)
                    const double e1 = (k + 0.5) / kRays, e2 = radicalInverse(uint32_t(k));
                    const double cosH = std::sqrt((1 - e2) / (1 + (a2 - 1) * e2)), sinH = std::sqrt(std::max(0.0, 1 - cosH * cosH));
                    const double phi = 2 * kPi * e1;
                    const V3 H{sinH * std::cos(phi), sinH * std::sin(phi), cosH};
                    const double VdotH = dot(V, H);
                    const V3 L = H * (2 * VdotH) - V;
                    if (L[2] <= 0 || VdotH <= 0) continue;
                    // (f cos / pdf, the pdf D NdotH / (4 VdotH))
                    const double vis = 0.5 / (L[2] * std::sqrt(mu * mu * (1 - a2) + a2) + mu * std::sqrt(L[2] * L[2] * (1 - a2) + a2));
                    const double g = vis * L[2] * 4 * VdotH / cosH, f = std::pow(1 - VdotH, 5);
                    A += g * (1 - f), B += g * f, C += g * VdotH * std::pow(1 - VdotH, 6);
                    for (int m = 0; m < AlbedoTable::kF; ++m) {
                        const double root = double(m) / (AlbedoTable::kF - 1);
                        Dd[m] += g * (m == AlbedoTable::kF - 1 ? 1.0 : dielectricFresnel(VdotH, (1 + root) / (1 - root)));
                    }
                }
                t->a[j][i] = float(A / kRays), t->b[j][i] = float(B / kRays), t->c[j][i] = float(C / kRays);
                for (int m = 0; m < AlbedoTable::kF; ++m) t->d[m][j][i] = float(Dd[m] / kRays);
            }
        }
        return *t;
    }();
    return table;
}
// Read between the table's roughnesses and cosines.
double albedoLookup(const float (&m)[AlbedoTable::kN][AlbedoTable::kN], double rough, double NdotV) {
    const double x = std::clamp(NdotV, 0.0, 1.0) * (AlbedoTable::kN - 1), y = std::clamp(rough, 0.0, 1.0) * (AlbedoTable::kN - 1);
    const int i = std::min(AlbedoTable::kN - 2, int(x)), j = std::min(AlbedoTable::kN - 2, int(y));
    const double fx = x - i, fy = y - j;
    return (m[j][i] * (1 - fx) + m[j][i + 1] * fx) * (1 - fy) + (m[j + 1][i] * (1 - fx) + m[j + 1][i + 1] * fx) * fy;
}
void albedoAt(double rough, double NdotV, double& A, double& B, double& C) {
    const AlbedoTable& t = albedoTable();
    A = albedoLookup(t.a, rough, NdotV), B = albedoLookup(t.b, rough, NdotV), C = albedoLookup(t.c, rough, NdotV);
}
// A dielectric whose reflectance straight on is f0.
double dielectricAlbedo(double f0, double rough, double NdotV) {
    const AlbedoTable& t = albedoTable();
    const double x = std::sqrt(std::clamp(f0, 0.0, 1.0)) * (AlbedoTable::kF - 1);
    const int m = std::min(AlbedoTable::kF - 2, int(x));
    const double f = x - m;
    return albedoLookup(t.d[m], rough, NdotV) * (1 - f) + albedoLookup(t.d[m + 1], rough, NdotV) * f;
}

double reflectanceOfIor(double eta) {
    const double r = (eta - 1) / (eta + 1);
    return r * r;
}
double iorOfReflectance(double f0) {
    const double s = std::sqrt(std::clamp(f0, 0.0, 0.9999));
    return (1 + s) / (1 - s);
}

// An open surface at one point: its inputs there, and what follows from them.
struct OpenSurface {
    double baseWeight = 1, base[3] = {0.8, 0.8, 0.8}, metal = 0;
    double specWeight = 1, specColor[3] = {1, 1, 1}, rough = 0.3, ior = 1.5;
    double transWeight = 0, trans[3] = {1, 1, 1};
    double coatWeight = 0, coat[3] = {1, 1, 1}, coatRough = 0, coatIor = 1.6;
    double emission[3] = {0, 0, 0};  // linear (the luminance taken in)
    double opacity = 1;
    // (worked out by prepare())
    double eta = 1.5, f0 = 0.04;     // the specular layer's index under what is above it (air, or the coat), its weight in
    double coatF0 = 0;
    double metalF0[3] = {0, 0, 0}, metalTint[3] = {0, 0, 0};  // F82's: Schlick's F0 and the tint's a
    double coatTint[3] = {1, 1, 1};

    void prepare() {
        const double above = 1 + (std::max(1.0, coatIor) - 1) * std::clamp(coatWeight, 0.0, 1.0);
        f0 = std::clamp(reflectanceOfIor(std::max(1e-3, ior) / above) * std::max(0.0, specWeight), 0.0, 0.9999);
        eta = iorOfReflectance(f0);
        coatF0 = reflectanceOfIor(std::max(1.0, coatIor));
        const double mu = 1.0 / 7, k6 = mu * std::pow(1 - mu, 6);
        for (int k = 0; k < 3; ++k) {
            metalF0[k] = std::clamp(baseWeight * base[k], 0.0, 1.0);
            const double schlick = metalF0[k] + (1 - metalF0[k]) * std::pow(1 - mu, 5);
            metalTint[k] = schlick * (1 - std::clamp(specColor[k], 0.0, 1.0)) / k6;
            coatTint[k] = 1 + (std::max(0.0, coat[k]) - 1) * coatWeight;
        }
    }
    // F82-tinted metal reflectance at cosine c.
    double metalFresnel(int k, double c) const {
        return std::max(0.0, metalF0[k] + (1 - metalF0[k]) * std::pow(1 - c, 5) - metalTint[k] * c * std::pow(1 - c, 6));
    }
    // The dielectric specular's directional albedo towards the eye (each channel), and the coat's.
    void albedos(double NdotV, double* spec, double& coatAlbedo, double* metalAlbedo) const {
        double A, B, C;
        albedoAt(rough, NdotV, A, B, C);
        const double dielectric = dielectricAlbedo(f0, rough, NdotV);
        for (int k = 0; k < 3; ++k) {
            spec[k] = std::max(0.0, specColor[k]) * dielectric;
            metalAlbedo[k] = std::max(0.0, specWeight) * std::max(0.0, metalF0[k] * A + B - metalTint[k] * C);
        }
        coatAlbedo = coatWeight > 0 ? coatWeight * dielectricAlbedo(coatF0, coatRough, NdotV) : 0;
    }
};

// Light from direction L (its colour arriving `E`) reflected towards V by the surface (normal N): the lobes times
// NdotL, added to `out`.
void openDirect(const OpenSurface& s, const V3& N, const V3& V, const V3& L, double NdotV, const double* E, double* out) {
    const double NdotL = dot(N, L);
    if (NdotL <= 0) return;
    const V3 H = unit(L + V);
    const double NdotH = std::max(0.0, dot(N, H)), VdotH = std::max(0.0, dot(V, H));
    double spec[3], coatAlbedo, metalAlbedo[3];
    s.albedos(NdotV, spec, coatAlbedo, metalAlbedo);
    const double lobe = ggxLobe(NdotH, NdotL, NdotV, s.rough);
    const double Fd = s.f0 > 0 ? dielectricFresnel(VdotH, s.eta) : 0.0;
    const double coatLobe = s.coatWeight > 0 ? s.coatWeight * dielectricFresnel(VdotH, std::max(1.0, s.coatIor)) * ggxLobe(NdotH, NdotL, NdotV, s.coatRough) : 0.0;
    for (int k = 0; k < 3; ++k) {
        const double diffuse = s.baseWeight * s.base[k] / kPi * (1 - s.transWeight) * (1 - std::min(1.0, spec[k]));
        const double dielectric = Fd * s.specColor[k] * lobe + diffuse;
        const double metal = std::max(0.0, s.specWeight) * s.metalFresnel(k, VdotH) * lobe;
        const double under = dielectric + (metal - dielectric) * s.metal;
        out[k] += (coatLobe + under * s.coatTint[k] * (1 - coatAlbedo)) * E[k] * NdotL;
    }
}

// Light from all round: `diffuse` the radiance a white diffuse face facing N gives back, `reflected(r, rough, rgb)`
// what a mirror of that roughness facing N sees along r; added to `out`, with the emission. Returns the share of what
// is behind the surface it lets through (its transmission).
double openAmbient(const OpenSurface& s, const V3& N, const V3& V, double NdotV, const float* diffuse,
                   const std::function<void(const V3&, double, float*)>& reflected, double* out) {
    double spec[3], coatAlbedo, metalAlbedo[3];
    s.albedos(NdotV, spec, coatAlbedo, metalAlbedo);
    const V3 R = N * (2 * dot(N, V)) - V;
    float sr[3], cr[3] = {0, 0, 0};
    reflected(R, s.rough, sr);
    if (s.coatWeight > 0) reflected(R, s.coatRough, cr);
    double through = 0;
    for (int k = 0; k < 3; ++k) {
        const double keep = 1 - std::min(1.0, spec[k]);
        const double dielectric = sr[k] * spec[k] + diffuse[k] * s.baseWeight * s.base[k] * (1 - s.transWeight) * keep;
        const double metal = sr[k] * metalAlbedo[k];
        const double under = dielectric + (metal - dielectric) * s.metal;
        const double coated = s.coatTint[k] * (1 - coatAlbedo);
        out[k] += cr[k] * coatAlbedo + (under + s.emission[k]) * coated;
        // (the light through it: transmission's colour, under the specular and the coat)
        const double w = k == 0 ? 0.2126 : k == 1 ? 0.7152 : 0.0722;
        through += w * (1 - s.metal) * s.transWeight * std::max(0.0, s.trans[k]) * keep * coated;
    }
    return std::clamp(through, 0.0, 1.0);
}

// ---- Shadow maps ---------------------------------------------------------------------------------------------------

}  // namespace

struct ModelShadowMap {
    using V3 = std::array<double, 3>;
    bool perspective = false;
    V3 origin, right, up, forward;
    double extent = 1;  // orthographic: half the width covered; perspective: tan of half the angle
    int size = 0;
    std::vector<float> depth;  // nearest along `forward`; +inf where nothing
    // The nearest of each ground's sources (by the ground's index), over the texels they cover (x0, y0, w, h); none
    // when every source falls on one ground (or none), where `depth` is already theirs.
    struct Ground {
        int x0 = 0, y0 = 0, w = 0, h = 0;
        std::vector<float> depth;
        float at(int x, int y) const {
            return x < x0 || y < y0 || x >= x0 + w || y >= y0 + h ? std::numeric_limits<float>::infinity()
                                                                  : depth[size_t(y - y0) * size_t(w) + size_t(x - x0)];
        }
    };
    std::vector<Ground> grounds;
    double texelWorld = 0;     // orthographic: a texel's width
    bool map(const V3& P, double& u, double& v, double& d) const {
        const V3 q{P[0] - origin[0], P[1] - origin[1], P[2] - origin[2]};
        auto dt = [](const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
        d = dt(q, forward);
        double x = dt(q, right), y = dt(q, up);
        if (perspective) {
            if (d <= 1e-6) return false;
            x /= d * extent, y /= d * extent;
        } else {
            x /= extent, y /= extent;
        }
        u = (x * 0.5 + 0.5) * size, v = (0.5 - y * 0.5) * size;
        return true;
    }
};

namespace {

using ShadowMap = ModelShadowMap;
std::atomic<uint64_t> gShadowPasses{0};

V3 basisUp(const V3& f) { return std::fabs(f[1]) < 0.99 ? V3{0, 1, 0} : V3{1, 0, 0}; }

// What casts into a map: triangles, the picture whose alpha (at least a half) is where they cast over those of one
// material (-1: all; null: they cast whole), and the ground their shadow falls on (-1: none); or what draws itself.
struct ShadowSource {
    const PosedTriangles* t;
    const ModelTexture* coverage;
    int material;
    int ground;
    const std::function<void(const ModelShadowView&, std::vector<float>&)>* draw;
};

// One pass over the sources for a light: the map over a sphere (centre, radius) for a sun, from the light for a spot.
ShadowMap buildShadowFrom(const std::vector<ShadowSource>& sources, const ModelLight& light, const V3& centre, double radius, int size,
                          bool serial) {
    ++gShadowPasses;
    ShadowMap m;
    m.size = size;
    m.forward = unit(light.direction);
    m.right = unit(cross(m.forward, basisUp(m.forward)));
    m.up = cross(m.right, m.forward);
    if (light.kind == ModelLight::Kind::Spot) {
        m.perspective = true;
        m.origin = light.position;
        m.extent = std::tan(std::clamp(light.outerCone, 0.01, 1.5));
    } else {
        m.origin = centre - m.forward * (radius * 2);
        m.extent = radius * 1.01;
        m.texelWorld = 2 * m.extent / size;
    }
    m.depth.assign(size_t(size) * size_t(size), std::numeric_limits<float>::infinity());
    // Each ground's layer over the texels its sources reach, when they don't all fall on one.
    {
        std::vector<int> distinct;
        for (const ShadowSource& src : sources)
            if (std::find(distinct.begin(), distinct.end(), src.ground) == distinct.end()) distinct.push_back(src.ground);
        if (distinct.size() > 1) {
            std::vector<std::array<int, 4>> box;  // (x0, y0, x1, y1), empty while x0 > x1
            for (const ShadowSource& src : sources) {
                if (src.ground < 0) continue;
                if (box.size() <= size_t(src.ground)) box.resize(size_t(src.ground) + 1, {size, size, -1, -1});
                std::array<int, 4>& b = box[size_t(src.ground)];
                if (src.draw) {
                    b = {0, 0, size - 1, size - 1};  // (it may cover any of it)
                    continue;
                }
                const std::vector<float>& q = src.t->positions;
                for (size_t i = 0; i + 2 < q.size(); i += 3) {
                    double u, v, d;
                    if (!m.map({q[i], q[i + 1], q[i + 2]}, u, v, d)) {
                        b = {0, 0, size - 1, size - 1};  // (behind a spot: it may cover any of it)
                        break;
                    }
                    b[0] = std::min(b[0], std::max(0, pixelFloor(u))), b[1] = std::min(b[1], std::max(0, pixelFloor(v)));
                    b[2] = std::max(b[2], std::min(size - 1, pixelCeil(u))), b[3] = std::max(b[3], std::min(size - 1, pixelCeil(v)));
                }
            }
            m.grounds.resize(box.size());
            for (size_t g = 0; g < box.size(); ++g) {
                const std::array<int, 4>& b = box[g];
                if (b[0] > b[2] || b[1] > b[3]) continue;
                ShadowMap::Ground& l = m.grounds[g];
                l.x0 = b[0], l.y0 = b[1], l.w = b[2] - b[0] + 1, l.h = b[3] - b[1] + 1;
                l.depth.assign(size_t(l.w) * size_t(l.h), std::numeric_limits<float>::infinity());
            }
        }
    }
    // The triangles in the map's pixels, both sides, the nearest kept.
    for (const ShadowSource& src : sources) {
    ShadowMap::Ground* layer = src.ground >= 0 && size_t(src.ground) < m.grounds.size() && !m.grounds[size_t(src.ground)].depth.empty()
                                   ? &m.grounds[size_t(src.ground)]
                                   : nullptr;
    if (src.draw) {
        // (one that draws itself: into a map of its own, then kept where it is nearer)
        ModelShadowView view;
        view.perspective = m.perspective, view.origin = m.origin, view.right = m.right, view.up = m.up, view.forward = m.forward;
        view.extent = m.extent, view.size = size;
        std::vector<float> own(size_t(size) * size_t(size), std::numeric_limits<float>::infinity());
        (*src.draw)(view, own);
        if (own.size() != m.depth.size()) continue;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                const float d = own[at];
                if (!(d < std::numeric_limits<float>::infinity())) continue;
                m.depth[at] = std::min(m.depth[at], d);
                if (layer && x >= layer->x0 && y >= layer->y0 && x < layer->x0 + layer->w && y < layer->y0 + layer->h) {
                    float& gz = layer->depth[size_t(y - layer->y0) * size_t(layer->w) + size_t(x - layer->x0)];
                    gz = std::min(gz, d);
                }
            }
        continue;
    }
    const PosedTriangles& t = *src.t;
    struct P {
        double u, v, d;
        bool ok;
    };
    std::vector<P> pts(t.positions.size() / 3);
    for (size_t i = 0; i < pts.size(); ++i) {
        P& p = pts[i];
        p.ok = m.map({t.positions[i * 3], t.positions[i * 3 + 1], t.positions[i * 3 + 2]}, p.u, p.v, p.d);
    }
    bool hasUv = t.uvs.size() >= pts.size() * 2;
    for (const uint32_t i : t.indices) hasUv = hasUv && i < pts.size();
    if (!hasUv && !src.coverage) hasUv = true;  // (nothing sampled)
    const int bands = (size + 63) / 64;
    eachBand(bands, serial, [&](int b) {
        const int y0 = b * 64, y1 = std::min(size, y0 + 64);
        for (size_t i = 0; i + 2 < t.indices.size(); i += 3) {
            if (t.indices[i] >= pts.size() || t.indices[i + 1] >= pts.size() || t.indices[i + 2] >= pts.size()) continue;
            const P &a = pts[t.indices[i]], &bb = pts[t.indices[i + 1]], &c = pts[t.indices[i + 2]];
            if (!a.ok || !bb.ok || !c.ok) continue;
            const size_t tri = i / 3;
            const ModelTexture* cover = src.coverage && hasUv && (src.material < 0 || (tri < t.materials.size() && t.materials[tri] == src.material))
                                            ? src.coverage
                                            : nullptr;
            const double area = (bb.u - a.u) * (c.v - a.v) - (bb.v - a.v) * (c.u - a.u);
            if (std::fabs(area) < 1e-12) continue;
            const int ty0 = std::max(y0, pixelFloor(std::min({a.v, bb.v, c.v}))), ty1 = std::min(y1 - 1, pixelCeil(std::max({a.v, bb.v, c.v})));
            const int tx0 = std::max(0, pixelFloor(std::min({a.u, bb.u, c.u}))), tx1 = std::min(size - 1, pixelCeil(std::max({a.u, bb.u, c.u})));
            for (int y = ty0; y <= ty1; ++y)
                for (int x = tx0; x <= tx1; ++x) {
                    const double px = x + 0.5, py = y + 0.5;
                    const double w0 = ((bb.u - px) * (c.v - py) - (bb.v - py) * (c.u - px)) / area;
                    const double w1 = ((c.u - px) * (a.v - py) - (c.v - py) * (a.u - px)) / area;
                    const double w2 = 1 - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    // (depth along the light: straight across an orthographic map, its reciprocal across a perspective one)
                    const float d = float(m.perspective ? 1 / (w0 / a.d + w1 / bb.d + w2 / c.d) : w0 * a.d + w1 * bb.d + w2 * c.d);
                    const size_t at = size_t(y) * size_t(size) + size_t(x);
                    float& z = m.depth[at];
                    float* gz = layer && x >= layer->x0 && y >= layer->y0 && x < layer->x0 + layer->w && y < layer->y0 + layer->h
                                    ? &layer->depth[size_t(y - layer->y0) * size_t(layer->w) + size_t(x - layer->x0)]
                                    : nullptr;
                    if (!(d < z) && !(gz && d < *gz)) continue;
                    if (cover) {
                        // (the picture's alpha there, its uvs perspective-correct across a perspective map)
                        double k0 = w0, k1 = w1, k2 = w2;
                        if (m.perspective) {
                            k0 /= a.d, k1 /= bb.d, k2 /= c.d;
                            const double sum = k0 + k1 + k2;
                            k0 /= sum, k1 /= sum, k2 /= sum;
                        }
                        const uint32_t i0 = t.indices[i], i1 = t.indices[i + 1], i2 = t.indices[i + 2];
                        const double u = k0 * t.uvs[i0 * 2] + k1 * t.uvs[i1 * 2] + k2 * t.uvs[i2 * 2];
                        const double v = k0 * t.uvs[i0 * 2 + 1] + k1 * t.uvs[i1 * 2 + 1] + k2 * t.uvs[i2 * 2 + 1];
                        float cv[4];
                        bilinear(*cover, 0, u, v, cv);
                        if (cv[3] < 0.5f) continue;
                    }
                    if (d < z) z = d;
                    if (gz && d < *gz) *gz = d;
                }
        }
    });
    }
    return m;
}

// The scene's own triangles' map (without a shared world).
ShadowMap buildShadow(const ModelScene& s, const ModelLight& light, const V3& centre, double radius, int size, bool serial) {
    return buildShadowFrom({{&s.triangles, s.picture && !s.picture->levels.empty() ? s.picture.get() : nullptr, s.pictureMaterial, -1, nullptr}}, light,
                           centre, radius, size, serial);
}

// How much of the light reaches P (0..1), over 3 x 3 texels, with a bias against the surface's own shadow.
// `ground` (0 or more): only the sources falling on that ground shadow P.
double lightVisible(const ShadowMap& m, const V3& P, double NdotL, int ground = -1) {
    double u, v, d;
    if (!m.map(P, u, v, d)) return 1;
    const double texel = m.perspective ? 2 * m.extent * d / m.size : m.texelWorld;
    const double slope = std::sqrt(std::max(0.0, 1 - NdotL * NdotL)) / std::max(0.1, NdotL);
    const double bias = texel * (1.5 + 1.5 * std::min(slope, 10.0));
    const ShadowMap::Ground* layer = ground >= 0 && size_t(ground) < m.grounds.size() ? &m.grounds[size_t(ground)] : nullptr;
    double lit = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int x = int(std::floor(u)) + dx, y = int(std::floor(v)) + dy;
            if (x < 0 || y < 0 || x >= m.size || y >= m.size) {
                lit += 1;
                continue;
            }
            const size_t at = size_t(y) * size_t(m.size) + size_t(x);
            const float z = ground >= 0 && !m.grounds.empty() ? (layer ? layer->at(x, y) : std::numeric_limits<float>::infinity()) : m.depth[at];
            lit += z + bias >= d ? 1 : 0;
        }
    return lit / 9;
}

// ---- Lights --------------------------------------------------------------------------------------------------------

// The light's direction towards it from P and what it brings (rgb); false when none reaches.
bool incoming(const ModelLight& l, const V3& P, V3& L, double* E) {
    double k = l.intensity;
    if (l.kind == ModelLight::Kind::Directional) {
        L = unit(l.direction * -1);
    } else {
        const V3 d = l.position - P;
        const double d2 = std::max(1e-12, dot(d, d));
        L = d * (1 / std::sqrt(d2));
        k /= d2;
        if (l.kind == ModelLight::Kind::Spot) {
            const double cd = dot(unit(l.direction), L * -1);
            const double co = std::cos(l.outerCone), ci = std::cos(std::min(l.innerCone, l.outerCone));
            const double t = std::clamp((cd - co) / std::max(1e-4, ci - co), 0.0, 1.0);
            k *= t * t;
        }
    }
    for (int c = 0; c < 3; ++c) E[c] = l.color[size_t(c)] * k;
    return k > 0;
}

// ---- Projection ----------------------------------------------------------------------------------------------------

// The nearest surface's depth in front of a projector, over its picture (at most 2048 texels across), both sides of
// every triangle; +inf where nothing is.
struct ProjectorDepth {
    int w = 0, h = 0;
    double k = 1;  // texels a projector pixel
    std::vector<float> z;
};

}  // namespace

bool ModelCamera::project(const std::array<double, 3>& X, double& px, double& py, double* z) const {
    const V3 q = X - C;
    const double x = R[0] * q[0] + R[1] * q[1] + R[2] * q[2], y = R[3] * q[0] + R[4] * q[1] + R[5] * q[2],
                 d = R[6] * q[0] + R[7] * q[1] + R[8] * q[2];
    if (z) *z = d;
    if (!(d > nearZ)) return false;
    const double a = x / d, b = y / d;
    px = screen[0] * a + screen[1] * b + screen[2];
    py = screen[3] * a + screen[4] * b + screen[5];
    return true;
}

std::array<double, 3> ModelCamera::ray(double px, double py) const {
    const double det = screen[0] * screen[4] - screen[1] * screen[3];
    const double ix = px - screen[2], iy = py - screen[5];
    const double a = (screen[4] * ix - screen[1] * iy) / det, b = (-screen[3] * ix + screen[0] * iy) / det;
    // R's transpose takes the camera's (a, b, 1) into the world.
    return {R[0] * a + R[3] * b + R[6], R[1] * a + R[4] * b + R[7], R[2] * a + R[5] * b + R[8]};
}

namespace {

// A triangle on screen: corners in pixels with 1 / depth, and for each corner its weights on the model triangle's own
// corners (cut by the near plane, a corner can lie along an edge).
struct ScreenTri {
    uint32_t tri = 0;  // the model triangle
    double x[3], y[3], iz[3];
    double b[3][3];    // corner k's weights on the triangle's corners
    double area = 0;
    int y0 = 0, y1 = 0;  // sample rows
};

// The model triangle's weights at a picture point (perspective-correct), from one of its screen triangles.
void weightsAt(const ScreenTri& t, double px, double py, double* w, double* iz = nullptr) {
    const double l0 = ((t.x[1] - px) * (t.y[2] - py) - (t.y[1] - py) * (t.x[2] - px)) / t.area;
    const double l1 = ((t.x[2] - px) * (t.y[0] - py) - (t.y[2] - py) * (t.x[0] - px)) / t.area;
    const double l2 = 1 - l0 - l1;
    const double z = l0 * t.iz[0] + l1 * t.iz[1] + l2 * t.iz[2];
    if (iz) *iz = z;
    const double k0 = l0 * t.iz[0] / z, k1 = l1 * t.iz[1] / z, k2 = l2 * t.iz[2] / z;
    for (int c = 0; c < 3; ++c) w[c] = k0 * t.b[0][c] + k1 * t.b[1][c] + k2 * t.b[2][c];
}

ProjectorDepth buildProjectorDepth(const PosedTriangles& T, const ModelProjection& pr, bool serial) {
    ProjectorDepth d;
    d.k = std::min(1.0, 2048 / std::max({pr.width, pr.height, 1.0}));
    d.w = std::max(1, int(std::ceil(pr.width * d.k))), d.h = std::max(1, int(std::ceil(pr.height * d.k)));
    d.z.assign(size_t(d.w) * size_t(d.h), std::numeric_limits<float>::infinity());
    struct Pt {
        double u, v, z;
    };
    const ModelCamera& cam = pr.camera;
    const double nearZ = std::max(cam.nearZ, 1e-9) * 2;
    auto depthOf = [&](const V3& X) {
        const V3 q = X - V3{cam.C[0], cam.C[1], cam.C[2]};
        return cam.R[6] * q[0] + cam.R[7] * q[1] + cam.R[8] * q[2];
    };
    auto toPt = [&](const V3& X, Pt& p) {
        double px = 0, py = 0;
        if (!cam.project({X[0], X[1], X[2]}, px, py, &p.z)) return false;
        p.u = px * d.k, p.v = py * d.k;
        return true;
    };
    // The screen triangles: each model triangle cut where it crosses the projector's near plane (the part in front of
    // it kept), so a wall reaching behind the projector still hides what is beyond it.
    std::vector<std::array<Pt, 3>> tris;
    const size_t n = T.positions.size() / 3;
    for (size_t i = 0; i + 2 < T.indices.size(); i += 3) {
        if (T.indices[i] >= n || T.indices[i + 1] >= n || T.indices[i + 2] >= n) continue;
        V3 X[3];
        double z[3];
        for (int k = 0; k < 3; ++k) {
            const size_t j = T.indices[i + size_t(k)];
            X[k] = {T.positions[j * 3], T.positions[j * 3 + 1], T.positions[j * 3 + 2]};
            z[k] = depthOf(X[k]);
        }
        V3 poly[4];
        int m = 0;
        for (int k = 0; k < 3; ++k) {
            const int l = (k + 1) % 3;
            const bool in = z[k] >= nearZ, nextIn = z[l] >= nearZ;
            if (in) poly[m++] = X[k];
            if (in != nextIn) {
                const double t = (nearZ - z[k]) / (z[l] - z[k]);
                poly[m++] = X[k] + (X[l] - X[k]) * t;
            }
        }
        if (m < 3) continue;
        Pt q[4];
        bool ok = true;
        for (int k = 0; k < m && ok; ++k) ok = toPt(poly[k], q[k]);
        if (!ok) continue;
        for (int k = 1; k + 1 < m; ++k) tris.push_back({q[0], q[k], q[k + 1]});
    }
    const int bands = (d.h + 63) / 64;
    eachBand(bands, serial, [&](int b) {
        const int y0 = b * 64, y1 = std::min(d.h, y0 + 64);
        for (const auto& tri : tris) {
            const Pt &a = tri[0], &bb = tri[1], &c = tri[2];
            const double area = (bb.u - a.u) * (c.v - a.v) - (bb.v - a.v) * (c.u - a.u);
            if (std::fabs(area) < 1e-12) continue;
            const int ty0 = std::max(y0, pixelFloor(std::min({a.v, bb.v, c.v}))), ty1 = std::min(y1 - 1, pixelCeil(std::max({a.v, bb.v, c.v})));
            const int tx0 = std::max(0, pixelFloor(std::min({a.u, bb.u, c.u}))), tx1 = std::min(d.w - 1, pixelCeil(std::max({a.u, bb.u, c.u})));
            for (int y = ty0; y <= ty1; ++y)
                for (int x = tx0; x <= tx1; ++x) {
                    const double px = x + 0.5, py = y + 0.5;
                    const double w0 = ((bb.u - px) * (c.v - py) - (bb.v - py) * (c.u - px)) / area;
                    const double w1 = ((c.u - px) * (a.v - py) - (c.v - py) * (a.u - px)) / area;
                    const double w2 = 1 - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    const float z = float(1 / (w0 / a.z + w1 / bb.z + w2 / c.z));
                    float& o = d.z[size_t(y) * size_t(d.w) + size_t(x)];
                    if (z < o) o = z;
                }
        }
    });
    return d;
}

// A coordinate within a millionth of a pixel of a texel's middle taken as it (so a picture seen back through its own
// projector is sampled exactly).
double snappedTexel(double v) {
    const double r = std::floor(v) + 0.5;
    return std::fabs(v - r) < 1e-6 ? r : v;
}

// How much of the projector's picture reaches P (0..1, over 2 x 2 texels) and where in it (pixels): none behind it,
// facing away from it (`front`: the surface's front normal) or behind a nearer surface.
double projectorReaches(const ModelProjection& pr, const ProjectorDepth& d, const V3& P, const V3& front, double& px, double& py) {
    double z = 0;
    if (!pr.camera.project(P, px, py, &z)) return 0;
    if (!(px >= -1 && py >= -1 && px <= pr.width + 1 && py <= pr.height + 1)) return 0;  // (outside its picture)
    const V3 to = unit(pr.camera.C - P);
    const double facing = dot(front, to);
    if (facing <= 0) return 0;
    // (a texel's width on the surface there, wider as it turns away from the projector, against its own depth)
    const double focal = std::max(1e-9, std::hypot(pr.camera.screen[0], pr.camera.screen[3]));
    const double slope = std::sqrt(std::max(0.0, 1 - facing * facing)) / std::max(0.1, facing);
    const double bias = z / (focal * d.k) * (1.5 + 1.5 * std::min(slope, 10.0)) + z * 1e-6;
    // (the four texels round it, weighted as bilinear filtering weighs them: a point on a texel's middle takes that
    // texel alone, so the picture seen back through its own projector reaches every surface it shows)
    const double u = snappedTexel(px * d.k) - 0.5, v = snappedTexel(py * d.k) - 0.5;
    const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
    const double fx = u - x0, fy = v - y0;
    double seen = 0;
    for (int dy = 0; dy <= 1; ++dy)
        for (int dx = 0; dx <= 1; ++dx) {
            const double wgt = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy);
            if (wgt <= 0) continue;
            const int x = std::clamp(x0 + dx, 0, d.w - 1), y = std::clamp(y0 + dy, 0, d.h - 1);
            seen += d.z[size_t(y) * size_t(d.w) + size_t(x)] + bias >= z ? wgt : 0;
        }
    return seen;
}

const ModelMaterial& defaultMaterial() {
    static const ModelMaterial m = [] {
        ModelMaterial d;
        d.metallic = 0, d.roughness = 0.5f;
        return d;
    }();
    return m;
}

}  // namespace

Image renderModel(const ModelScene& s, const ModelCamera& cam, int w, int h, std::vector<float>* depthOut, const ModelRenderOptions& o) {
    w = std::max(0, w), h = std::max(0, h);
    Image out(w, h);
    if (depthOut) depthOut->assign(size_t(w) * size_t(h), 0.0f);
    if (w == 0 || h == 0) return out;
    // Every vertex with a normal, uv, tangent and colour (posedTriangles gives them all; a hand-made set may not).
    const size_t nv = s.triangles.positions.size() / 3;
    PosedTriangles filled;
    const bool whole = s.triangles.normals.size() == nv * 3 && s.triangles.uvs.size() == nv * 2 &&
                       s.triangles.tangents.size() == nv * 4 && s.triangles.colors.size() == nv * 4;
    if (!whole) {
        filled = s.triangles;
        filled.normals.resize(nv * 3, 0.0f), filled.uvs.resize(nv * 2, 0.0f), filled.tangents.resize(nv * 4, 0.0f), filled.colors.resize(nv * 4, 1.0f);
    }
    const PosedTriangles& T = whole ? s.triangles : filled;
    const bool ownLit = !s.ownLight.empty() && s.ownLight.size() == nv * 6;
    const size_t nt = T.indices.size() / 3;
    for (const uint32_t i : T.indices)
        if (i >= nv) return out;  // (indices past the vertices: nothing drawn)
    auto material = [&](uint32_t tri) -> const ModelMaterial& {
        const int m = tri < T.materials.size() ? T.materials[tri] : -1;
        return s.model && m >= 0 && size_t(m) < s.model->materials.size() ? s.model->materials[size_t(m)] : defaultMaterial();
    };
    auto texture = [&](int id) -> const ModelTexture* {
        return s.model && id >= 0 && size_t(id) < s.model->textures.size() ? &s.model->textures[size_t(id)] : nullptr;
    };
    auto pictureOn = [&](uint32_t tri) {
        return s.picture && (s.pictureMaterial < 0 || (tri < T.materials.size() && T.materials[tri] == s.pictureMaterial));
    };
    auto position = [&](uint32_t v) { return V3{T.positions[v * 3], T.positions[v * 3 + 1], T.positions[v * 3 + 2]}; };

    // The camera's view of every corner, then each triangle cut by the near plane and put on screen.
    std::vector<V3> cs(nv);
    for (size_t i = 0; i < nv; ++i) {
        const V3 q = position(uint32_t(i)) - cam.C;
        cs[i] = {cam.R[0] * q[0] + cam.R[1] * q[1] + cam.R[2] * q[2], cam.R[3] * q[0] + cam.R[4] * q[1] + cam.R[5] * q[2],
                 cam.R[6] * q[0] + cam.R[7] * q[1] + cam.R[8] * q[2]};
    }
    std::vector<ScreenTri> tris;
    const double sw = w * kSamples, sh = h * kSamples;
    for (size_t t = 0; t < nt; ++t) {
        const uint32_t ix[3] = {T.indices[t * 3], T.indices[t * 3 + 1], T.indices[t * 3 + 2]};
        const V3 p[3] = {cs[ix[0]], cs[ix[1]], cs[ix[2]]};
        const ModelMaterial& mat = material(uint32_t(t));
        // Facing away (counter-clockwise faces front, as glTF has it): hidden unless two-sided.
        if (!mat.doubleSided && dot(cross(p[1] - p[0], p[2] - p[0]), p[0]) >= 0) continue;
        // Cut by the near plane (Sutherland-Hodgman, one plane), corners carrying their weights.
        struct Cv {
            V3 p;
            double b[3];
        };
        std::vector<Cv> poly, kept;
        for (int k = 0; k < 3; ++k) {
            Cv c{p[k], {0, 0, 0}};
            c.b[k] = 1;
            poly.push_back(c);
        }
        for (size_t i = 0; i < poly.size(); ++i) {
            const Cv &a = poly[i], &b = poly[(i + 1) % poly.size()];
            const double da = a.p[2] - cam.nearZ, db = b.p[2] - cam.nearZ;
            if (da >= 0) kept.push_back(a);
            if ((da >= 0) != (db >= 0)) {
                const double f = da / (da - db);
                Cv m;
                m.p = a.p + (b.p - a.p) * f;
                for (int k = 0; k < 3; ++k) m.b[k] = a.b[k] + (b.b[k] - a.b[k]) * f;
                kept.push_back(m);
            }
        }
        for (size_t k = 1; k + 1 < kept.size(); ++k) {
            ScreenTri st;
            st.tri = uint32_t(t);
            const Cv* c[3] = {&kept[0], &kept[k], &kept[k + 1]};
            double ymin = 1e300, ymax = -1e300, xmin = 1e300, xmax = -1e300;
            for (int v = 0; v < 3; ++v) {
                const double a = c[v]->p[0] / c[v]->p[2], b = c[v]->p[1] / c[v]->p[2];
                st.x[v] = cam.screen[0] * a + cam.screen[1] * b + cam.screen[2];
                st.y[v] = cam.screen[3] * a + cam.screen[4] * b + cam.screen[5];
                st.iz[v] = 1 / c[v]->p[2];
                std::copy(c[v]->b, c[v]->b + 3, st.b[v]);
                ymin = std::min(ymin, st.y[v]), ymax = std::max(ymax, st.y[v]);
                xmin = std::min(xmin, st.x[v]), xmax = std::max(xmax, st.x[v]);
            }
            st.area = (st.x[1] - st.x[0]) * (st.y[2] - st.y[0]) - (st.y[1] - st.y[0]) * (st.x[2] - st.x[0]);
            if (std::fabs(st.area) < 1e-12 || xmax < 0 || xmin > w || ymax < 0 || ymin > h) continue;
            st.y0 = std::max(0, pixelFloor(ymin * kSamples - 0.5));
            st.y1 = std::min(int(sh) - 1, pixelCeil(ymax * kSamples - 0.5));
            if (st.y1 < st.y0) continue;
            tris.push_back(st);
        }
    }
    (void)sw;

    // Shadow maps for the lights that cast them, over the model's bounds.
    V3 centre{0, 0, 0};
    double radius = 1;
    {
        std::array<double, 3> lo, hi;
        if (modelBounds(T, lo, hi)) {
            centre = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
            radius = std::max(1e-6, std::sqrt(dot(V3{hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}, V3{hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]})) / 2);
        }
    }
    std::vector<std::shared_ptr<const ShadowMap>> shadows(s.lights.size()), groundMaps;
    int groundIndex = -1;  // (with a shared world: the ground's index among the scene's grounds)
    if (s.shadowWorld) {
        // One map a light for every caster in the scene, shared with the rest of it.
        for (size_t i = 0; i < s.lights.size(); ++i)
            if (s.lights[i].shadows && s.lights[i].kind != ModelLight::Kind::Point && nt > 0) shadows[i] = s.shadowWorld->map(s.lights[i], std::max(64, o.shadowSize), o.serial);
        for (const int k : s.groundCasters)
            if (k >= 0 && size_t(k) < s.shadowWorld->casters.size()) groundIndex = s.shadowWorld->casters[size_t(k)].ground;
        groundMaps = shadows;
        if (groundIndex < 0) std::fill(groundMaps.begin(), groundMaps.end(), nullptr);  // (no caster's shadow falls on it)
    } else {
        for (size_t i = 0; i < s.lights.size(); ++i)
            if (s.castsShadows && s.lights[i].shadows && s.lights[i].kind != ModelLight::Kind::Point && nt > 0)
                shadows[i] = std::make_shared<ShadowMap>(buildShadow(s, s.lights[i], centre, radius, std::max(64, o.shadowSize), o.serial));
        groundMaps = shadows;
    }
    const std::shared_ptr<const ModelEnvironment::Prepared> env =
        s.environment ? prepare(*s.environment, o.serial) : nullptr;
    const V3 eye = cam.C;
    const ModelProjection* projection =
        s.projection && s.projection->picture && !s.projection->picture->levels.empty() && s.projection->width > 0 && s.projection->height > 0
            ? s.projection.get()
            : nullptr;
    const ProjectorDepth projectorDepth = projection ? buildProjectorDepth(T, *projection, o.serial) : ProjectorDepth{};
    // The projected picture at P on model triangle `tri` (straight colour) and how much of it is laid over (0: none).
    auto paintAt = [&](uint32_t tri, const V3& P, float* rgb) {
        if (!projection) return 0.0f;
        if (projection->material >= 0 && !(tri < T.materials.size() && T.materials[tri] == projection->material)) return 0.0f;
        const uint32_t i0 = T.indices[size_t(tri) * 3], i1 = T.indices[size_t(tri) * 3 + 1], i2 = T.indices[size_t(tri) * 3 + 2];
        V3 front = unit(cross(position(i1) - position(i0), position(i2) - position(i0)));
        // (a two-sided face seen from behind shows its back: the picture lands on the side towards the camera)
        if (material(tri).doubleSided && dot(front, eye - P) < 0) front = front * -1.0;
        double px = 0, py = 0;
        const double reach = projectorReaches(*projection, projectorDepth, P, front, px, py);
        if (!(reach > 0)) return 0.0f;
        const double u = snappedTexel(px) / projection->width, v = snappedTexel(py) / projection->height;
        if (!(u >= 0 && v >= 0 && u <= 1 && v <= 1)) return 0.0f;
        float c[4];
        bilinear(*projection->picture, 0, u, v, c);
        if (!(c[3] > 1e-6f)) return 0.0f;
        for (int k = 0; k < 3; ++k) rgb[k] = c[k] / c[3];
        return float(std::clamp(double(c[3]), 0.0, 1.0) * reach * std::clamp(double(projection->mix), 0.0, 1.0));
    };

    // The triangles reaching each band of rows, in order.
    const int bands = (h + kBand - 1) / kBand;
    std::vector<std::vector<uint32_t>> inBand(static_cast<size_t>(bands));
    for (uint32_t i = 0; i < tris.size(); ++i) {
        const int b0 = tris[i].y0 / (kBand * kSamples), b1 = std::min(bands - 1, tris[i].y1 / (kBand * kSamples));
        for (int b = b0; b <= b1; ++b) inBand[size_t(b)].push_back(i);
    }

    // A surface's light towards the camera at weights `wt` on model triangle `tri`, with uv derivatives for its
    // textures; rgb and alpha (straight).
    auto shade = [&](uint32_t tri, const double* wt, const double* wx, const double* wy, float* rgba) {
        const uint32_t ix[3] = {T.indices[size_t(tri) * 3], T.indices[size_t(tri) * 3 + 1], T.indices[size_t(tri) * 3 + 2]};
        auto lerp = [&](const std::vector<float>& a, size_t n, size_t k, const double* ww) {
            return ww[0] * a[ix[0] * n + k] + ww[1] * a[ix[1] * n + k] + ww[2] * a[ix[2] * n + k];
        };
        const ModelMaterial& m = material(tri);
        const V3 P{lerp(T.positions, 3, 0, wt), lerp(T.positions, 3, 1, wt), lerp(T.positions, 3, 2, wt)};
        const double u = lerp(T.uvs, 2, 0, wt), v = lerp(T.uvs, 2, 1, wt);
        const double dux = lerp(T.uvs, 2, 0, wx) - u, dvx = lerp(T.uvs, 2, 1, wx) - v, duy = lerp(T.uvs, 2, 0, wy) - u, dvy = lerp(T.uvs, 2, 1, wy) - v;
        auto tex = [&](int id, float* c) {
            const ModelTexture* t = texture(id);
            if (!t) return false;
            sampleTexture(*t, u, v, dux, dvx, duy, dvy, c);
            return true;
        };
        float base[4] = {m.baseColor[0], m.baseColor[1], m.baseColor[2], m.baseColor[3]}, c[4];
        if (ownLit) {
            // (as a 3D title lights itself: its own light at the corners, the shadows of that light's map)
            double f[6];
            for (size_t k = 0; k < 6; ++k) f[k] = lerp(s.ownLight, 6, k, wt);
            float pic[4] = {0, 0, 0, 0};
            if (f[2] != 0 && tex(m.baseTexture, pic) && pic[3] > 1e-6f)
                for (int k = 0; k < 3; ++k) pic[k] /= pic[3];
            double vis = 1;
            if (s.ownLightShadows >= 0 && size_t(s.ownLightShadows) < s.lights.size() && shadows[size_t(s.ownLightShadows)]) {
                V3 L;
                double E[3];
                if (incoming(s.lights[size_t(s.ownLightShadows)], P, L, E)) {
                    const V3 pa = position(ix[0]), pb = position(ix[1]), pc = position(ix[2]);
                    V3 geo = unit(cross(pb - pa, pc - pa));
                    if (dot(geo, unit(eye - P)) < 0) geo = geo * -1;
                    vis = lightVisible(*shadows[size_t(s.ownLightShadows)], P, std::max(0.0, dot(geo, L)));
                }
            }
            const double lm = s.ownAmbient + (f[0] - s.ownAmbient) * vis, la = f[1] * vis;
            for (int k = 0; k < 3; ++k) {
                const double b = pic[k] * f[2] + f[3 + k];
                rgba[k] = float(std::pow(std::clamp(b * lm + la, 0.0, 1.0), 2.4));
            }
            rgba[3] = 1;
            return;
        }
        // (an open surface: the settings' over these triangles, else their material's own)
        const OpenPbrMaterial* open = s.surface && (s.surfaceMaterial < 0 || (tri < T.materials.size() && T.materials[tri] == s.surfaceMaterial))
                                          ? s.surface.get()
                                          : m.open.get();
        // An open surface's input there: its value times its texture's (rgb; a number in [0]); the texture's alpha.
        auto input = [&](const OpenPbrInput& in, bool colour, float* out) {
            std::copy(in.value.begin(), in.value.end(), out);
            const ModelTexture* t = in.picture ? in.picture.get() : texture(in.texture);
            if (!t || t->levels.empty()) return 1.0f;
            float q[4];
            sampleTexture(*t, u, v, dux, dvx, duy, dvy, q);
            const bool floats = !t->levels[0].rgbaLinear.empty();
            if (floats && q[3] > 1e-6f)  // (pictures are premultiplied)
                for (int k = 0; k < 3; ++k) q[k] /= q[3];
            if (colour) {
                for (int k = 0; k < 3; ++k) out[k] *= q[k];
            } else {
                // (a number as the texture is written: an sRGB one's colours as they are shown)
                if (!floats && t->srgb)
                    for (int k = 0; k < 3; ++k)
                        q[k] = q[k] <= 0.0031308f ? q[k] * 12.92f : 1.055f * std::pow(std::max(0.0f, q[k]), 1 / 2.4f) - 0.055f;
                out[0] *= in.channel >= 0 && in.channel < 4 ? q[in.channel] : 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2];
            }
            return q[3];
        };
        float paint[3] = {0, 0, 0};
        const float painted = paintAt(tri, P, paint);
        // (a picture projected as it is, over what is there)
        // (straight colour: the paint over the surface, as much of the pixel as the surface covers: a hole in it stays
        // a hole)
        auto overlay = [&] {
            if (!(painted > 0) || projection->lit) return;
            for (int k = 0; k < 3; ++k) rgba[k] = paint[k] * painted + rgba[k] * (1 - painted);
        };
        const bool pictured = pictureOn(tri);
        if (pictured) {
            sampleTexture(*s.picture, u, v, dux, dvx, duy, dvy, c);  // (premultiplied)
            for (int k = 0; k < 3; ++k) base[k] = c[3] > 1e-6f ? c[k] / c[3] : 0.0f;
            base[3] *= c[3];
            if (s.pictureAsIs) {
                if (painted > 0 && projection->lit)  // (over the picture shown as it is: in place of its colour)
                    for (int k = 0; k < 3; ++k) base[k] += (paint[k] - base[k]) * painted;
                for (int k = 0; k < 3; ++k) rgba[k] = base[k];
                rgba[3] = std::clamp(base[3], 0.0f, 1.0f);
                overlay();
                return;
            }
        } else if (open) {
            base[3] = input(open->inputs[OpenPbrMaterial::BaseColor], true, base);
            for (int k = 0; k < 4; ++k) base[k] *= float(lerp(T.colors, 4, size_t(k), wt));
        } else {
            if (tex(m.baseTexture, c))
                for (int k = 0; k < 4; ++k) base[k] *= c[k];
            for (int k = 0; k < 4; ++k) base[k] *= float(lerp(T.colors, 4, size_t(k), wt));
        }
        if (painted > 0 && projection->lit)
            for (int k = 0; k < 3; ++k) base[k] += (paint[k] - base[k]) * painted;
        double metallic = m.metallic, rough = m.roughness;
        if (tex(m.metallicRoughnessTexture, c)) rough *= c[1], metallic *= c[2];
        rough = std::clamp(rough, 0.03, 1.0), metallic = std::clamp(metallic, 0.0, 1.0);
        const V3 V = unit(eye - P);
        const V3 pa = position(ix[0]), pb = position(ix[1]), pc = position(ix[2]);
        const V3 geo = unit(cross(pb - pa, pc - pa));
        const bool back = dot(geo, V) < 0;
        V3 N = unit(V3{lerp(T.normals, 3, 0, wt), lerp(T.normals, 3, 1, wt), lerp(T.normals, 3, 2, wt)});
        const bool turned = back && m.doubleSided;  // (the back of a two-sided face: its whole frame turned over)
        if (turned) N = N * -1;
        const OpenPbrInput* bend = open && open->inputs[OpenPbrMaterial::GeometryNormal].textured() ? &open->inputs[OpenPbrMaterial::GeometryNormal] : nullptr;
        const float normalScale = bend ? bend->value[0] : m.normalScale;
        if (bend) {
            const ModelTexture* t = bend->picture ? bend->picture.get() : texture(bend->texture);
            if (t && !t->levels.empty()) sampleTexture(*t, u, v, dux, dvx, duy, dvy, c);
            else bend = nullptr;
        }
        if ((bend || (!open && tex(m.normalTexture, c))) && !T.tangents.empty()) {
            V3 Tg = V3{lerp(T.tangents, 4, 0, wt), lerp(T.tangents, 4, 1, wt), lerp(T.tangents, 4, 2, wt)} * (turned ? -1 : 1);
            const double sign = (T.tangents[ix[0] * 4 + 3] < 0 ? -1 : 1) * (turned ? -1 : 1);
            if (dot(Tg, Tg) > 1e-12) {
                Tg = unit(Tg - N * dot(N, Tg));
                const V3 B = cross(N, Tg) * sign;
                const double nx = (c[0] * 2 - 1) * normalScale, ny = (c[1] * 2 - 1) * normalScale, nz = c[2] * 2 - 1;
                N = unit(Tg * nx + B * ny + N * nz);
            }
        }
        if (open) {
            // An open surface (media/OpenPbr.h): its inputs here, its lobes under each light and the light from all round.
            OpenSurface os;
            float q[3];
            auto number = [&](OpenPbrMaterial::Input i) {
                input(open->inputs[i], false, q);
                return double(q[0]);
            };
            auto colour = [&](OpenPbrMaterial::Input i, double* to) {
                input(open->inputs[i], true, q);
                for (int k = 0; k < 3; ++k) to[k] = std::max(0.0f, q[k]);
            };
            for (int k = 0; k < 3; ++k) os.base[k] = std::max(0.0f, base[k]);
            os.baseWeight = std::clamp(number(OpenPbrMaterial::BaseWeight), 0.0, 1.0);
            os.metal = std::clamp(number(OpenPbrMaterial::BaseMetalness), 0.0, 1.0);
            os.specWeight = std::max(0.0, number(OpenPbrMaterial::SpecularWeight));
            colour(OpenPbrMaterial::SpecularColor, os.specColor);
            os.rough = std::clamp(number(OpenPbrMaterial::SpecularRoughness), 0.03, 1.0);
            os.ior = std::max(1.0, number(OpenPbrMaterial::SpecularIor));
            os.transWeight = std::clamp(number(OpenPbrMaterial::TransmissionWeight), 0.0, 1.0);
            colour(OpenPbrMaterial::TransmissionColor, os.trans);
            os.coatWeight = std::clamp(number(OpenPbrMaterial::CoatWeight), 0.0, 1.0);
            colour(OpenPbrMaterial::CoatColor, os.coat);
            os.coatRough = std::clamp(number(OpenPbrMaterial::CoatRoughness), 0.03, 1.0);
            os.coatIor = std::max(1.0, number(OpenPbrMaterial::CoatIor));
            const double luminance = std::max(0.0, number(OpenPbrMaterial::EmissionLuminance)) / 100;
            colour(OpenPbrMaterial::EmissionColor, os.emission);
            for (double& e : os.emission) e *= luminance;
            // (a file's material sees through only where it is blended, as glTF has it; the settings' always)
            const bool seeThrough = open == s.surface.get() || m.alpha == ModelMaterial::Alpha::Blend;
            os.opacity = seeThrough ? std::clamp(number(OpenPbrMaterial::GeometryOpacity) * base[3], 0.0, 1.0) : pictured ? std::clamp(double(base[3]), 0.0, 1.0) : 1.0;
            os.prepare();
            const double NdotV = std::max(1e-4, dot(N, V));
            double col[3] = {0, 0, 0};
            for (size_t li = 0; li < s.lights.size(); ++li) {
                V3 L;
                double E[3];
                if (!incoming(s.lights[li], P, L, E) || dot(N, L) <= 0) continue;
                double vis = 1;
                if (shadows[li]) vis = lightVisible(*shadows[li], P, std::max(0.0, dot(geo * (back ? -1.0 : 1.0), L)));
                if (vis <= 0) continue;
                for (double& e : E) e *= vis;
                openDirect(os, N, V, L, NdotV, E, col);
            }
            float diff[3], amb[3] = {s.ambient[0], s.ambient[1], s.ambient[2]};
            if (env) {
                diffuseLight(*env, N, s.environmentRotation, diff);
                for (float& k : diff) k *= s.environmentIntensity;
            } else {
                std::copy(amb, amb + 3, diff);
            }
            const double through = openAmbient(os, N, V, NdotV, diff, [&](const V3& r, double rough, float* out) {
                if (env) {
                    reflectedLight(*env, r, rough, s.environmentRotation, out);
                    for (int k = 0; k < 3; ++k) out[k] *= s.environmentIntensity;
                } else {
                    std::copy(amb, amb + 3, out);
                }
            }, col);
            // (what it lets through of what is behind is left uncovered: its own light stays whole over it)
            const double kept = 1 - through;
            rgba[3] = float(os.opacity * kept);
            for (int k = 0; k < 3; ++k) rgba[k] = rgba[3] > 0 ? float(col[k] / std::max(kept, 1e-6)) : 0.0f;
            overlay();
            return;
        }
        const double NdotV = std::max(1e-4, dot(N, V));
        const double cd[3] = {base[0] * (1 - metallic), base[1] * (1 - metallic), base[2] * (1 - metallic)};
        const double f0[3] = {0.04 + (base[0] - 0.04) * metallic, 0.04 + (base[1] - 0.04) * metallic, 0.04 + (base[2] - 0.04) * metallic};
        const double a = rough * rough, a2 = a * a;
        double col[3] = {0, 0, 0};
        for (size_t li = 0; li < s.lights.size(); ++li) {
            V3 L;
            double E[3];
            if (!incoming(s.lights[li], P, L, E)) continue;
            const double NdotL = dot(N, L);
            if (NdotL <= 0) continue;
            double vis = 1;
            if (shadows[li]) vis = lightVisible(*shadows[li], P, std::max(0.0, dot(geo * (back ? -1.0 : 1.0), L)));
            if (vis <= 0) continue;
            const V3 H = unit(L + V);
            const double NdotH = std::max(0.0, dot(N, H)), VdotH = std::max(0.0, dot(V, H));
            const double dd = NdotH * NdotH * (a2 - 1) + 1;
            const double D = a2 / (kPi * dd * dd);
            const double Vis = 0.5 / (NdotL * std::sqrt(NdotV * NdotV * (1 - a2) + a2) + NdotV * std::sqrt(NdotL * NdotL * (1 - a2) + a2));
            const double fw = std::pow(1 - VdotH, 5);
            for (int k = 0; k < 3; ++k) {
                const double F = f0[k] + (1 - f0[k]) * fw;
                col[k] += ((1 - F) * cd[k] / kPi + F * D * Vis) * E[k] * NdotL * vis;
            }
        }
        // Light from all round: the picture of the scene, else the ambient colour.
        double A, B;
        environmentBrdf(rough, NdotV, A, B);
        float diff[3], spec[3];
        if (env) {
            diffuseLight(*env, N, s.environmentRotation, diff);
            reflectedLight(*env, N * (2 * dot(N, V)) - V, rough, s.environmentRotation, spec);
            for (int k = 0; k < 3; ++k) diff[k] *= s.environmentIntensity, spec[k] *= s.environmentIntensity;
        } else {
            for (int k = 0; k < 3; ++k) diff[k] = spec[k] = s.ambient[size_t(k)];
        }
        float em[3] = {m.emissive[0], m.emissive[1], m.emissive[2]};
        if (tex(m.emissiveTexture, c))
            for (int k = 0; k < 3; ++k) em[k] *= c[k];
        for (int k = 0; k < 3; ++k) {
            const double ks = f0[k] * A + B;
            rgba[k] = float(col[k] + cd[k] * diff[k] * (1 - ks) + spec[k] * ks + em[k]);
        }
        rgba[3] = m.alpha == ModelMaterial::Alpha::Blend || pictured ? std::clamp(base[3], 0.0f, 1.0f) : 1.0f;
        overlay();
    };
    // What a masked material lets through at a sample.
    auto maskPasses = [&](uint32_t tri, const double* wt) {
        const ModelMaterial& m = material(tri);
        if (m.alpha != ModelMaterial::Alpha::Mask) return true;
        const uint32_t ix[3] = {T.indices[size_t(tri) * 3], T.indices[size_t(tri) * 3 + 1], T.indices[size_t(tri) * 3 + 2]};
        double alpha = m.baseColor[3] * (wt[0] * T.colors[ix[0] * 4 + 3] + wt[1] * T.colors[ix[1] * 4 + 3] + wt[2] * T.colors[ix[2] * 4 + 3]);
        if (const ModelTexture* t = pictureOn(tri) ? s.picture.get() : texture(m.baseTexture)) {
            float c[4];
            const double u = wt[0] * T.uvs[ix[0] * 2] + wt[1] * T.uvs[ix[1] * 2] + wt[2] * T.uvs[ix[2] * 2];
            const double v = wt[0] * T.uvs[ix[0] * 2 + 1] + wt[1] * T.uvs[ix[1] * 2 + 1] + wt[2] * T.uvs[ix[2] * 2 + 1];
            bilinear(*t, 0, u, v, c);
            alpha *= c[3];
        }
        return alpha >= m.alphaCutoff;
    };
    // The shadows on the ground at P: the share of the light they take away.
    auto groundShadow = [&](const V3& P) {
        const V3 up{0, 1, 0};
        double all = 0, lit = 0;
        for (size_t li = 0; li < s.lights.size(); ++li) {
            V3 L;
            double E[3];
            if (!incoming(s.lights[li], P, L, E)) continue;
            const double NdotL = dot(up, L);
            if (NdotL <= 0) continue;
            const float Ef[3] = {float(E[0]), float(E[1]), float(E[2])};
            const double e = luma(Ef) * NdotL;
            all += e;
            lit += e * (groundMaps[li] ? lightVisible(*groundMaps[li], P, NdotL, groundIndex) : 1);
        }
        float amb[3];
        if (env) {
            diffuseLight(*env, up, s.environmentRotation, amb);
            for (float& k : amb) k *= s.environmentIntensity * float(kPi);
        } else {
            for (int k = 0; k < 3; ++k) amb[k] = s.ambient[size_t(k)] * float(kPi);
        }
        all += luma(amb), lit += luma(amb);
        return all > 0 ? std::clamp(1 - lit / all, 0.0, 1.0) : 0.0;
    };

    eachBand(bands, o.serial, [&](int band) {
        const int oy0 = band * kBand, oy1 = std::min(h, oy0 + kBand);
        const int sy0 = oy0 * kSamples, rows = (oy1 - oy0) * kSamples, cols = w * kSamples;
        std::vector<float> iz(size_t(rows) * size_t(cols), 0.0f);
        std::vector<int32_t> id(iz.size(), -1);
        for (const uint32_t ti : inBand[size_t(band)]) {
            const ScreenTri& t = tris[ti];
            const int y0 = std::max(sy0, t.y0), y1 = std::min(sy0 + rows - 1, t.y1);
            const double xmin = std::min({t.x[0], t.x[1], t.x[2]}), xmax = std::max({t.x[0], t.x[1], t.x[2]});
            const int x0 = std::max(0, pixelFloor(xmin * kSamples - 0.5)), x1 = std::min(cols - 1, pixelCeil(xmax * kSamples - 0.5));
            const bool masked = material(t.tri).alpha == ModelMaterial::Alpha::Mask;
            for (int y = y0; y <= y1; ++y) {
                const double py = (y + 0.5) / kSamples;
                for (int x = x0; x <= x1; ++x) {
                    const double px = (x + 0.5) / kSamples;
                    const double l0 = ((t.x[1] - px) * (t.y[2] - py) - (t.y[1] - py) * (t.x[2] - px)) / t.area;
                    const double l1 = ((t.x[2] - px) * (t.y[0] - py) - (t.y[2] - py) * (t.x[0] - px)) / t.area;
                    const double l2 = 1 - l0 - l1;
                    if (l0 < 0 || l1 < 0 || l2 < 0) continue;
                    const float z = float(l0 * t.iz[0] + l1 * t.iz[1] + l2 * t.iz[2]);
                    const size_t i = size_t(y - sy0) * size_t(cols) + size_t(x);
                    if (z <= iz[i]) continue;
                    if (masked) {
                        double wt[3];
                        weightsAt(t, px, py, wt);
                        if (!maskPasses(t.tri, wt)) continue;
                    }
                    iz[i] = z;
                    id[i] = int32_t(ti);
                }
            }
        }
        // Each pixel: every screen triangle in it shaded once at the middle of its samples, the ground's shadows
        // where none is.
        for (int y = oy0; y < oy1; ++y)
            for (int x = 0; x < w; ++x) {
                int32_t ids[kSamples * kSamples];
                double sx[kSamples * kSamples], sy[kSamples * kSamples];
                float nearest = 0;
                int n = 0;
                for (int j = 0; j < kSamples; ++j)
                    for (int i = 0; i < kSamples; ++i) {
                        const size_t k = size_t((y - oy0) * kSamples + j) * size_t(cols) + size_t(x * kSamples + i);
                        ids[n] = id[k];
                        sx[n] = x + (i + 0.5) / kSamples, sy[n] = y + (j + 0.5) / kSamples;
                        nearest = std::max(nearest, iz[k]);
                        ++n;
                    }
                float acc[4] = {0, 0, 0, 0};
                int empty = 0;
                bool done[kSamples * kSamples] = {};
                for (int a = 0; a < n; ++a) {
                    if (ids[a] < 0) {
                        ++empty;
                        continue;
                    }
                    if (done[a]) continue;
                    double cx = 0, cy = 0;
                    int count = 0;
                    for (int b = a; b < n; ++b)
                        if (ids[b] == ids[a]) cx += sx[b], cy += sy[b], ++count, done[b] = true;
                    cx /= count, cy /= count;
                    const ScreenTri& t = tris[size_t(ids[a])];
                    double wt[3], wx[3], wy[3];
                    weightsAt(t, cx, cy, wt);
                    weightsAt(t, cx + 1, cy, wx);
                    weightsAt(t, cx, cy + 1, wy);
                    float c[4];
                    shade(t.tri, wt, wx, wy, c);
                    const float share = float(count) / n * c[3];
                    for (int k = 0; k < 3; ++k) acc[k] += c[k] * share;
                    acc[3] += share;
                }
                if (empty > 0 && s.ground) {
                    const V3 d = cam.ray(x + 0.5, y + 0.5);
                    if (std::fabs(d[1]) > 1e-12) {
                        const double tt = (s.groundHeight - eye[1]) / d[1];
                        const V3 P = eye + d * tt;
                        double zc;
                        double px, py;
                        if (tt > 0 && cam.project(P, px, py, &zc)) {
                            const float shadow = float(groundShadow(P) * s.groundStrength * float(empty) / float(n));
                            acc[3] += shadow;
                            if (nearest <= 0 && shadow > 0) nearest = float(1 / zc);  // (the ground's depth where it alone is)
                        }
                    }
                }
                float* q = out.at(x, y);
                for (int k = 0; k < 4; ++k) q[k] = acc[k] * s.opacity;
                if (depthOut && nearest > 0) (*depthOut)[size_t(y) * size_t(w) + size_t(x)] = 1 / nearest;
            }
    });
    return out;
}

// ---- A shared scene of casters -------------------------------------------------------------------------------------

struct ModelShadowWorld::Made {
    ModelLight::Kind kind;
    std::array<double, 3> direction, position;
    double cone;
    int size;
    std::once_flag once;
    std::shared_ptr<const ModelShadowMap> map;
};

void ModelShadowWorld::reach(const PosedTriangles& t) {
    std::array<double, 3> a, b;
    if (!modelBounds(t, a, b)) return;
    for (size_t k = 0; k < 3; ++k) {
        lo[k] = bounded ? std::min(lo[k], a[k]) : a[k];
        hi[k] = bounded ? std::max(hi[k], b[k]) : b[k];
    }
    bounded = true;
}

void ModelShadowWorld::reach(const std::array<double, 3>& a, const std::array<double, 3>& b) {
    for (size_t k = 0; k < 3; ++k) {
        lo[k] = bounded ? std::min(lo[k], a[k]) : a[k];
        hi[k] = bounded ? std::max(hi[k], b[k]) : b[k];
    }
    bounded = true;
}

std::shared_ptr<const ModelShadowMap> ModelShadowWorld::map(const ModelLight& light, int size, bool serial) const {
    if (light.kind == ModelLight::Kind::Point || casters.empty() || !bounded) return nullptr;
    std::shared_ptr<Made> m;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        // (a sun's map depends only on its direction; a spot's on where it is and its cone too)
        const bool spot = light.kind == ModelLight::Kind::Spot;
        for (const std::shared_ptr<Made>& x : made_)
            if (x->kind == light.kind && x->direction == light.direction && x->size == size &&
                (!spot || (x->position == light.position && x->cone == light.outerCone)))
                m = x;
        if (!m) {
            m = std::make_shared<Made>();
            m->kind = light.kind, m->direction = light.direction, m->position = light.position, m->cone = light.outerCone, m->size = size;
            made_.push_back(m);
        }
    }
    std::call_once(m->once, [&] {
        std::vector<ShadowSource> sources;
        for (const Caster& c : casters)
            sources.push_back({&c.triangles, c.coverage && !c.coverage->levels.empty() ? c.coverage.get() : nullptr, c.coverageMaterial, c.ground,
                               c.draw ? &c.draw : nullptr});
        const V3 centre{(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
        const V3 span{hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
        const double radius = std::max(1e-6, std::sqrt(dot(span, span)) / 2);
        m->map = std::make_shared<const ModelShadowMap>(buildShadowFrom(sources, light, centre, radius, size, serial));
    });
    return m->map;
}

uint64_t modelShadowPasses() { return gShadowPasses.load(); }

double shadowMapLight(const ModelShadowMap& m, const std::array<double, 3>& P, double NdotL) { return lightVisible(m, P, NdotL); }

bool lightReaching(const ModelLight& light, const std::array<double, 3>& P, std::array<double, 3>& L, double E[3]) { return incoming(light, P, L, E); }

}  // namespace montage
