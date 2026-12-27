#include "StyleFx.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>

#include "Processing.h"
#include "audio/RoomResponse.h"
#include "core/MaskPath.h"
#include "core/Numbers.h"
#include "media/Double2.h"
#include "media/Sample4.h"

namespace montage::sfx {

namespace {

constexpr double kDeg = M_PI / 180;

enum class Edge { Transparent, Clamp, Wrap };

// Bilinear sample at (x, y) (pixel centres at +0.5).
inline Float4 sample4(const Image& img, double x, double y, Edge edge) {
    x -= 0.5;
    y -= 0.5;
    const int W = img.width, H = img.height;
    const int x0 = floorToInt(x), y0 = floorToInt(y);
    const float fx = float(x - x0), fy = float(y - y0);
    if (x0 >= 0 && y0 >= 0 && x0 < W - 1 && y0 < H - 1) {
        const float *a = img.at(x0, y0), *c = img.at(x0, y0 + 1);
        return between4(a, a + 4, c, c + 4, fx, fy);
    }
    static constexpr float kNothing[4] = {0, 0, 0, 0};
    auto px = [&](int xi, int yi) -> const float* {
        switch (edge) {
            case Edge::Clamp: xi = std::clamp(xi, 0, W - 1), yi = std::clamp(yi, 0, H - 1); break;
            case Edge::Wrap: xi = ((xi % W) + W) % W, yi = ((yi % H) + H) % H; break;
            case Edge::Transparent:
                if (xi < 0 || yi < 0 || xi >= W || yi >= H) return kNothing;
                break;
        }
        return img.at(xi, yi);
    };
    return between4(px(x0, y0), px(x0 + 1, y0), px(x0, y0 + 1), px(x0 + 1, y0 + 1), fx, fy);
}
inline void sample(const Image& img, double x, double y, float out[4], Edge edge) { store4(out, sample4(img, x, y, edge)); }

// Each pixel from wherever `from` says (it returns false to leave the pixel as it was).
template <class F>
void remap(Image& img, Edge edge, F from) {
    const Image src = img;
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < img.width; ++x) {
                double sx, sy;
                if (from(x + 0.5, y + 0.5, sx, sy)) sample(src, sx, sy, img.at(x, y), edge);
            }
    });
}

float lumaOf(const float* p) { return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]; }
Float4 lumaOf(Float4 r, Float4 g, Float4 b) { return 0.2126f * r + 0.7152f * g + 0.0722f * b; }

uint32_t hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

double fbm(double x, double y, double z, int octaves, uint32_t seed) {
    double sum = 0, amp = 1, norm = 0, f = 1;
    for (int o = 0; o < octaves; ++o) {
        sum += amp * valueNoise(x * f, y * f, z * f + o * 17.31, seed + uint32_t(o) * 101U);
        norm += amp;
        amp *= 0.5;
        f *= 2;
    }
    return sum / norm;
}

// The effect's centre, in frame pixels.
void centreOf(const Effect& e, FrameTime t, const Image& img, double pixelScale, double& cx, double& cy) {
    cx = img.width / 2.0 + e.p("center_x", t) * pixelScale;
    cy = img.height / 2.0 + e.p("center_y", t) * pixelScale;
}

float smoothstep(float a, float b, float x) {
    const float u = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return u * u * (3 - 2 * u);
}

}  // namespace

double valueNoise(double x, double y, double z, uint32_t seed) {
    const int ix = floorToInt(x), iy = floorToInt(y), iz = floorToInt(z);
    // (beyond an int's range, where a setting far out of the ordinary can lead, the fraction must stay one)
    auto whole = [](double v, int i) { return std::fabs(v) < 1e9 ? double(i) : std::floor(v); };
    const double fx = whole(x, ix), fy = whole(y, iy), fz = whole(z, iz);
    auto q = [](double u) { return u * u * u * (u * (u * 6 - 15) + 10); };
    const double ux = q(x - fx), uy = q(y - fy), uz = q(z - fz);
    auto lerp = [](double a, double b, double u) { return a + (b - a) * u; };
    const uint32_t across[2] = {uint32_t(ix) * 73856093U, (uint32_t(ix) + 1) * 73856093U};
    auto along = [&](uint32_t down, uint32_t slice) {
        const uint32_t line = hash(down * 19349663U ^ slice);
        auto v = [&](uint32_t a) { return double(hash(a ^ line) & 0xffffff) / double(0x7fffff) - 1; };
        return lerp(v(across[0]), v(across[1]), ux);
    };
    auto over = [&](uint32_t c) {
        const uint32_t slice = hash(c * 83492791U ^ seed);
        return lerp(along(uint32_t(iy), slice), along(uint32_t(iy) + 1, slice), uy);
    };
    return lerp(over(uint32_t(iz)), over(uint32_t(iz) + 1), uz);
}

// ---- Distort ----------------------------------------------------------------------

void waveWarp(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double height = e.p("height", t, 10) * pixelScale, width = std::max(1.0, e.p("width", t, 40) * pixelScale);
    if (std::fabs(height) < 1e-3) return;
    const double dir = e.p("direction", t, 0) * kDeg, dx = std::cos(dir), dy = std::sin(dir);
    const double phase = e.p("phase", t, 0) * kDeg + double(t) * e.p("speed", t, 0) * kDeg;
    const int shape = int(std::lround(e.p("shape", t, 0)));
    remap(img, Edge::Clamp, [&](double x, double y, double& sx, double& sy) {
        const double s = 2 * M_PI * (x * dx + y * dy) / width + phase;
        double w = std::sin(s);
        if (shape == 1) w = std::asin(w) * 2 / M_PI;                 // triangle
        else if (shape == 2) w = std::tanh(6 * w) / std::tanh(6.0);  // square, softened
        // Moved across the direction the waves travel in.
        sx = x + dy * height * w;
        sy = y - dx * height * w;
        return true;
    });
}

void twirl(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double angle = e.p("angle", t, 90) * kDeg;
    if (std::fabs(angle) < 1e-6) return;
    double cx, cy;
    centreOf(e, t, img, pixelScale, cx, cy);
    const double R = std::max(1.0, e.p("radius", t, 50) / 100 * std::hypot(img.width, img.height) / 2);
    remap(img, Edge::Clamp, [&](double x, double y, double& sx, double& sy) {
        const double rx = x - cx, ry = y - cy, r = std::hypot(rx, ry);
        if (r >= R) return false;
        const double a = -angle * (1 - r / R) * (1 - r / R), c = std::cos(a), s = std::sin(a);
        sx = cx + rx * c - ry * s;
        sy = cy + rx * s + ry * c;
        return true;
    });
}

void spherize(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double amount = std::clamp(e.p("amount", t, 50) / 100, -1.0, 1.0);
    if (std::fabs(amount) < 1e-4) return;
    double cx, cy;
    centreOf(e, t, img, pixelScale, cx, cy);
    const double R = std::max(1.0, e.p("radius", t, 50) / 100 * std::min(img.width, img.height) / 2.0);
    // Out (bulge) samples nearer the middle, so it grows; in (pinch) the other way.
    const double power = amount > 0 ? 1 + amount * 0.9 : 1 / (1 - amount * 0.9);
    remap(img, Edge::Clamp, [&](double x, double y, double& sx, double& sy) {
        const double rx = x - cx, ry = y - cy, r = std::hypot(rx, ry);
        if (r >= R || r < 1e-9) return false;
        const double k = std::pow(r / R, power) * R / r;
        sx = cx + rx * k;
        sy = cy + ry * k;
        return true;
    });
}

void ripple(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double amp = e.p("amplitude", t, 8) * pixelScale, lambda = std::max(1.0, e.p("wavelength", t, 40) * pixelScale);
    if (std::fabs(amp) < 1e-3) return;
    double cx, cy;
    centreOf(e, t, img, pixelScale, cx, cy);
    const double R = std::max(1.0, e.p("radius", t, 100) / 100 * std::hypot(img.width, img.height) / 2);
    const double phase = double(t) * e.p("speed", t, 20) * kDeg;
    remap(img, Edge::Clamp, [&](double x, double y, double& sx, double& sy) {
        const double rx = x - cx, ry = y - cy, r = std::hypot(rx, ry);
        if (r >= R || r < 1e-9) return false;
        // Rings moving outwards, dying away towards the edge of the radius.
        const double d = amp * std::sin(2 * M_PI * r / lambda - phase) * (1 - r / R);
        sx = cx + rx / r * (r + d);
        sy = cy + ry / r * (r + d);
        return true;
    });
}

void turbulentDisplace(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double amount = e.p("amount", t, 20) * pixelScale, size = std::max(1.0, e.p("size", t, 100) * pixelScale);
    if (std::fabs(amount) < 1e-3) return;
    const int octaves = std::clamp(int(std::lround(e.p("complexity", t, 3))), 1, 8);
    const double z = (e.p("evolution", t, 0) + double(t) * e.p("speed", t, 0)) / 360;
    const uint32_t seed = uint32_t(std::lround(e.p("seed", t, 0)));
    remap(img, Edge::Clamp, [&](double x, double y, double& sx, double& sy) {
        // In source pixels, so the pattern is the same at any preview size.
        const double u = x / size, v = y / size;
        sx = x + amount * fbm(u, v, z, octaves, seed * 2 + 1);
        sy = y + amount * fbm(u, v, z, octaves, seed * 2 + 2);
        return true;
    });
}

void motionTile(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double tw = std::clamp(e.p("tile_width", t, 100), 1.0, 100.0) / 100, th = std::clamp(e.p("tile_height", t, 100), 1.0, 100.0) / 100;
    const double ox = e.p("offset_x", t) * pixelScale, oy = e.p("offset_y", t) * pixelScale;
    const bool mirror = e.p("mirror", t) > 0.5;
    if (tw == 1 && th == 1 && ox == 0 && oy == 0) return;
    const double W = img.width, H = img.height, cw = W * tw, ch = H * th;
    remap(img, Edge::Wrap, [&](double x, double y, double& sx, double& sy) {
        // Tiles laid out from the middle, each a smaller copy of the whole frame.
        const double u = (x - ox - (W - cw) / 2) / cw, v = (y - oy - (H - ch) / 2) / ch;
        double fu = u - std::floor(u), fv = v - std::floor(v);
        if (mirror && (int64_t(std::floor(u)) & 1)) fu = 1 - fu;
        if (mirror && (int64_t(std::floor(v)) & 1)) fv = 1 - fv;
        sx = fu * W;
        sy = fv * H;
        return true;
    });
}

// ---- Stylize ----------------------------------------------------------------------

void findEdges(const Effect& e, FrameTime t, Image& img) {
    const bool invert = e.p("invert", t, 1) > 0.5;
    const float blend = float(std::clamp(e.p("blend", t, 0) / 100, 0.0, 1.0));
    const Image src = img;
    const int W = img.width, H = img.height;
    auto at = [&](int x, int y, int c) {
        const float* p = src.at(std::clamp(x, 0, W - 1), std::clamp(y, 0, H - 1));
        return p[3] > 0 ? p[c] / p[3] : 0.0f;
    };
    parallelRows(H, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < W; ++x) {
                float* p = img.at(x, y);
                const float a = p[3];
                if (a <= 0) continue;
                for (int c = 0; c < 3; ++c) {
                    // Sobel, each colour on its own; a full step reads as 1.
                    const float gx = at(x + 1, y - 1, c) + 2 * at(x + 1, y, c) + at(x + 1, y + 1, c) - at(x - 1, y - 1, c) -
                                     2 * at(x - 1, y, c) - at(x - 1, y + 1, c);
                    const float gy = at(x - 1, y + 1, c) + 2 * at(x, y + 1, c) + at(x + 1, y + 1, c) - at(x - 1, y - 1, c) -
                                     2 * at(x, y - 1, c) - at(x + 1, y - 1, c);
                    float edge = std::min(1.0f, std::hypot(gx, gy) / 4);
                    if (invert) edge = 1 - edge;
                    const float orig = p[c] / a;
                    p[c] = (edge + (orig - edge) * blend) * a;
                }
            }
    });
}

void emboss(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double dir = e.p("direction", t, 135) * kDeg, relief = std::max(0.25, e.p("relief", t, 2) * pixelScale);
    const float contrast = float(e.p("contrast", t, 100) / 100) * 2;
    const float blend = float(std::clamp(e.p("blend", t, 0) / 100, 0.0, 1.0));
    const Image src = img;
    const double dx = std::cos(dir) * relief, dy = -std::sin(dir) * relief;
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < img.width; ++x) {
                float* p = img.at(x, y);
                const float a = p[3];
                if (a <= 0) continue;
                float lit[4], shade[4];
                sample(src, x + 0.5 + dx, y + 0.5 + dy, lit, Edge::Clamp);
                sample(src, x + 0.5 - dx, y + 0.5 - dy, shade, Edge::Clamp);
                // Grey, raised where the picture brightens towards the light.
                const float v = std::clamp(0.5f + contrast * (lumaOf(lit) - lumaOf(shade)), 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c) p[c] = (v + (p[c] / a - v) * blend) * a;
            }
    });
}

void halftone(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double cell = std::max(2.0, e.p("dot_size", t, 8) * pixelScale);
    const double angle = e.p("angle", t, 45) * kDeg;
    const bool colour = e.p("mode", t, 0) > 0.5;
    const Image src = img;
    // Dots on a grid turned by `angle`; each dot's area is the ink the cell's tone needs. A dark cell's dot is wider
    // than the cell and reaches into its neighbours (drawn there round, not cut off at the cell's edge): a pixel is
    // inked by the most of the dots of its cell and the eight round it that reach it.
    const double reach = cell * std::sqrt(1 / M_PI) + 0.5;  // (the widest dot's soft edge)
    auto dot = [&](double x, double y, double ang, int channel) {
        const double c = std::cos(ang), s = std::sin(ang);
        // (a place within 1/1000 of a cell of the screen's lines is taken as on them, so a GPU's rounding cannot move a
        // pixel on one, such as the diagonal at 45 degrees, into the next cell: render/shaders/gpufilter.frag)
        auto onLine = [](double w) {
            const double k = std::floor(w + 0.5);
            return std::fabs(w - k) < 1e-3 ? k : w;
        };
        const double u = onLine((x * c + y * s) / cell), v = onLine((-x * s + y * c) / cell);
        float most = 0;
        // (its own cell first, then the neighbours whose widest dot could reach it)
        static constexpr int kAround[9][2] = {{0, 0}, {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
        for (const auto& o : kAround) {
            const double cu = std::floor(u) + o[0] + 0.5, cv = std::floor(v) + o[1] + 0.5;
            const double d = std::hypot(u - cu, v - cv) * cell;
            if ((o[0] != 0 || o[1] != 0) && !(d < reach)) continue;
            const double px = (cu * c - cv * s) * cell, py = (cu * s + cv * c) * cell;
            float at[4];
            sample(src, px, py, at, Edge::Clamp);
            const float a = at[3] > 0 ? at[3] : 1;
            const float tone = std::clamp(channel < 0 ? lumaOf(at) / a : at[channel] / a, 0.0f, 1.0f);
            const double r = cell * std::sqrt((1 - tone) / M_PI);
            most = std::max(most, smoothstep(float(r + 0.5), float(r - 0.5), float(d)));  // 1 inside the dot
        }
        return most;
    };
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < img.width; ++x) {
                float* p = img.at(x, y);
                const float a = p[3];
                if (a <= 0) continue;
                if (colour) {
                    static const double angles[3] = {15 * kDeg, 75 * kDeg, 0};
                    for (int c = 0; c < 3; ++c) p[c] = (1 - dot(x + 0.5, y + 0.5, angle + angles[c], c)) * a;
                } else {
                    const float v = 1 - dot(x + 0.5, y + 0.5, angle, -1);
                    p[0] = p[1] = p[2] = v * a;
                }
            }
    });
}

void duotone(const Effect& e, FrameTime t, Image& img) {
    const float lo[3] = {float(e.p("shadows.r", t, 0.08)), float(e.p("shadows.g", t, 0.1)), float(e.p("shadows.b", t, 0.35))};
    const float hi[3] = {float(e.p("highlights.r", t, 1)), float(e.p("highlights.g", t, 0.85)), float(e.p("highlights.b", t, 0.6))};
    const float mix = float(std::clamp(e.p("mix", t, 100) / 100, 0.0, 1.0));
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < img.width; ++x) {
                float* p = img.at(x, y);
                const float a = p[3];
                if (a <= 0) continue;
                const float l = std::clamp(lumaOf(p) / a, 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c) {
                    const float v = lo[c] + (hi[c] - lo[c]) * l;
                    p[c] += (v * a - p[c]) * mix;
                }
            }
    });
}

namespace {

// One row of a picture, sampled along it for four neighbouring pixels at once, as sample4 at the row's middle does for
// one: a plane to each channel, its end pixels held on past both ends.
struct HeldRow {
    static constexpr int kPast = 5;  // (what four neighbours that start there read)
    int width;
    size_t stride;
    std::vector<float> planes;
    bool opaque = false;

    explicit HeldRow(int w) : width(w), stride(size_t(w) + 2 * kPast + 3), planes(stride * 4) {}
    float* plane(int c) { return planes.data() + stride * size_t(c) + kPast; }
    const float* plane(int c) const { return planes.data() + stride * size_t(c) + kPast; }

    void take(const Image& img, int y) {
        // At its rows' middles between4 takes none of the row below, unless something infinite is there: so here.
        const float *p = img.row(y), *below = img.row(std::min(y + 1, img.height - 1));
        auto pixel = [&](size_t i) { return load4(p + i) + (load4(below + i) - load4(p + i)) * 0.0f; };
        float *r = plane(0), *g = plane(1), *b = plane(2), *a = plane(3);
        Int4 solid = Int4{-1, -1, -1, -1};
        for (int x = 0; x < width; x += 4) {
            Float4 v[4];
            for (int i = 0; i < 4; ++i) v[i] = pixel(size_t(std::min(x + i, width - 1)) * 4);
            const Pixels4 four = transposed({v[0], v[1], v[2], v[3]});
            store4(r + x, four.r), store4(g + x, four.g), store4(b + x, four.b), store4(a + x, four.a);
            solid &= four.a == 1.0f;
        }
        opaque = solid[0] && solid[1] && solid[2] && solid[3];
        for (int c = 0; c < 4; ++c) std::fill_n(plane(c) - kPast, kPast, plane(c)[0]), std::fill_n(plane(c) + width, kPast, plane(c)[width - 1]);
    }

    // Where four neighbours read: the pixel before each, and how far on from it to the next.
    struct Spots {
        int before[4];
        bool inOrder;
        Float4 along;
    };
    Spots spots(Double2 x01, Double2 x23) const {
        const int first = floorToInt(x01[0]);
        const Double2 f01 = x01 - Double2{double(first), first + 1.0}, f23 = x23 - Double2{first + 2.0, first + 3.0};
        const auto in = (f01 >= 0.0) & (f01 < 1.0) & (f23 >= 0.0) & (f23 < 1.0);
        if (in[0] && in[1]) return {{std::clamp(first, -kPast, width)}, true, Float4{float(f01[0]), float(f01[1]), float(f23[0]), float(f23[1])}};
        // Rounding has taken one over a pixel's edge.
        Spots s{{}, false, {}};
        for (int i = 0; i < 4; ++i) {
            const double x = i < 2 ? x01[i] : x23[i - 2];
            const int before = floorToInt(x);
            s.before[i] = std::clamp(before, -kPast, width), s.along[i] = float(x - before);
        }
        return s;
    }
    Float4 at(int c, const Spots& s) const {
        const float *p = plane(c) + s.before[0], *q = plane(c);
        const Float4 a = s.inOrder ? load4(p) : Float4{*p, q[s.before[1]], q[s.before[2]], q[s.before[3]]};
        const Float4 b = s.inOrder ? load4(p + 1) : Float4{p[1], q[s.before[1] + 1], q[s.before[2] + 1], q[s.before[3] + 1]};
        return a + (b - a) * s.along;
    }
    Float4 luma(const Spots& s) const { return lumaOf(at(0, s), at(1, s), at(2, s)); }
};

}  // namespace

bool vhsSetup(const Effect& e, FrameTime t, int W, int H, double pixelScale, VhsSetup& out) {
    const float amount = float(std::clamp(e.p("amount", t, 100) / 100, 0.0, 1.0));
    if (amount <= 0 || W <= 0 || H <= 0) return false;
    const float lines = float(e.p("scanlines", t, 30) / 100) * amount;
    const double tracking = e.p("tracking", t, 30) / 100 * amount;
    out.seed = hash(uint32_t(t) * 2654435761U + 12345U);
    const uint32_t seed = out.seed;
    // Each line wobbles a little; a band of bad tracking rolls up the frame; and the bottom
    // few lines tear sideways, where the heads switch.
    const double bandY = std::fmod(double(t) * 3.7 * pixelScale + double(seed % 997), double(H) * 1.5) - double(H) * 0.25;
    const double bandH = std::max(4.0, 0.06 * H), switchY = H * (1 - 0.025);
    out.shift.assign(size_t(H), 0.0);
    out.torn.assign(size_t(H), 0.0f);
    out.line.assign(size_t(H), 1.0f);
    for (int y = 0; y < H; ++y) {
        const double wobble = (double(hash(seed ^ uint32_t(y / std::max(1, int(2 * pixelScale)))) & 0xffff) / 65535.0 - 0.5) * 1.5 * pixelScale;
        const double inBand = std::max(0.0, 1 - std::fabs(y - bandY) / bandH);
        const double inSwitch = y >= switchY ? (y - switchY) / (H - switchY) : 0;
        out.shift[size_t(y)] = (wobble + inBand * inBand * 25 * pixelScale + inSwitch * 18 * pixelScale) * tracking;
        out.torn[size_t(y)] = float(std::max(inBand * inBand, inSwitch) * tracking);
        out.line[size_t(y)] = (int(y / std::max(1.0, pixelScale)) & 1) ? 1 - lines * 0.5f : 1.0f;
    }
    return true;
}

void vhs(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    VhsSetup setup;
    if (!vhsSetup(e, t, img.width, img.height, pixelScale, setup)) return;
    const float amount = float(std::clamp(e.p("amount", t, 100) / 100, 0.0, 1.0));
    const double bleed = e.p("bleed", t, 4) * pixelScale * amount;
    const float noise = float(e.p("noise", t, 30) / 100) * amount;
    const int W = img.width, H = img.height;
    const Image src = img;
    const uint32_t seed = setup.seed;
    // Tape's narrow bandwidth: soft brightness, and colour smeared and lagging behind it.
    const double soft = 1.2 * pixelScale * amount;
    const int taps = std::max(1, int(std::ceil(bleed)));
    std::vector<double> lag;
    for (int k = 0; k <= 2 * taps; ++k) lag.push_back(bleed * double(k) / taps);
    const int streak = std::max(1, int(3 * pixelScale));
    const float sat = 1 - 0.2f * amount;
    parallelRows(H, [&](int y0, int y1) {
        HeldRow row(W);
        // The noise at each pixel, and the least brightness a dropout there leaves it.
        std::vector<float> grain(size_t(W) + 3, 0.0f), least(size_t(W) + 3, 0.0f);
        for (int y = y0; y < y1; ++y) {
            row.take(src, y);
            const float torn = setup.torn[size_t(y)];
            // Streaky noise (a few pixels long), stronger where the tracking is bad.
            for (int x = 0; x < W; x += streak) {
                const uint32_t h = hash(seed ^ (uint32_t(y) * 2246822519U + uint32_t(x / streak)));
                const float n = float(h & 0xffff) / 65535.0f - 0.5f;
                const bool dropout = torn > 0.3f && (h >> 16) % 7 == 0;
                const int end = std::min(W, x + streak);
                std::fill(grain.begin() + x, grain.begin() + end, n * noise * (0.35f + torn * 1.5f));
                std::fill(least.begin() + x, least.begin() + end, dropout ? 0.85f : -std::numeric_limits<float>::infinity());
            }
            // Four pixels at once (those past the row's end are worked out and not kept).
            const Double2 shift = all2(setup.shift[size_t(y)]), half = all2(0.5);
            const Float4 line = all4(setup.line[size_t(y)]), zero = all4(0);
            for (int x = 0; x < W; x += 4) {
                const Double2 s01 = Double2{x + 0.5, x + 1.5} - shift, s23 = Double2{x + 2.5, x + 3.5} - shift;
                auto spots = [&](Double2 back) { return row.spots(s01 - back - half, s23 - back - half); };
                const HeldRow::Spots here = spots(all2(0));
                const Float4 a = row.at(3, here);
                const Int4 clear = a <= zero;
                const int n = std::min(4, W - x);
                float* p = img.at(x, y);
                if (!(clear[0] && clear[1] && clear[2] && clear[3])) {
                    Float4 l = (row.luma(here) * 2 + row.luma(spots(all2(soft))) + row.luma(spots(all2(-soft)))) / 4 / a;
                    Float4 cb = zero, cr = zero;
                    for (const double back : lag) {
                        const HeldRow::Spots q = spots(all2(back));
                        Float4 r = row.at(0, q), g = row.at(1, q), b = row.at(2, q), ql = lumaOf(r, g, b);
                        if (!row.opaque) {
                            Float4 qa = row.at(3, q);
                            qa = qa > zero ? qa : all4(1);
                            ql = ql / qa, r = r / qa, b = b / qa;
                        }
                        cb += b - ql, cr += r - ql;
                    }
                    cb = cb / float(lag.size()), cr = cr / float(lag.size());
                    l += load4(&grain[size_t(x)]);
                    const Float4 floor = load4(&least[size_t(x)]);
                    l = l < floor ? floor : l;
                    // Lifted blacks, a little less contrast and colour.
                    l = 0.04f * amount + l * (1 - 0.1f * amount);
                    Pixels4 out;
                    out.r = l + cr * sat, out.b = l + cb * sat;
                    out.g = (l - 0.2126f * out.r - 0.0722f * out.b) / 0.7152f;
                    for (Float4* v : {&out.r, &out.g, &out.b}) {
                        const Float4 lit = *v * line;
                        *v = (zero < lit ? lit : zero) * a;
                    }
                    out.a = a;
                    float four[16];
                    storePixels4(four, out);
                    std::copy_n(four, n * 4, p);
                }
                for (int i = 0; i < n; ++i)
                    if (clear[i]) sample(src, x + i + 0.5 - setup.shift[size_t(y)], y + 0.5, p + i * 4, Edge::Clamp);
            }
        }
    });
}

void tiltShift(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const double radius = e.p("blur", t, 12) * pixelScale;
    const double focus = e.p("focus", t, 50) / 100, width = std::max(0.0, e.p("width", t, 20) / 100);
    const double angle = e.p("angle", t, 0) * kDeg;
    const float sat = float(e.p("saturation", t, 120) / 100);
    if (radius >= 0.5) {
        Image blurred = img;
        gaussianBlur(blurred, radius);
        const double W = img.width, H = img.height, nx = -std::sin(angle), ny = std::cos(angle);
        const double cx = W / 2, cy = focus * H;
        parallelRows(img.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < img.width; ++x) {
                    // Sharp in the band, going soft over as far again either side.
                    const double d = std::fabs((x + 0.5 - cx) * nx + (y + 0.5 - cy) * ny) / H;
                    const float k = smoothstep(float(width / 2), float(width / 2 + std::max(0.02, width)), float(d));
                    float* p = img.at(x, y);
                    const float* b = blurred.at(x, y);
                    for (int c = 0; c < 4; ++c) p[c] += (b[c] - p[c]) * k;
                }
        });
    }
    if (std::fabs(sat - 1) > 1e-4f)
        parallelRows(img.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < img.width; ++x) {
                    float* p = img.at(x, y);
                    const float l = lumaOf(p);
                    for (int c = 0; c < 3; ++c) p[c] = std::max(0.0f, l + (p[c] - l) * sat);
                }
        });
}

bool cameraShakeMove(const Effect& e, FrameTime t, int w, int h, double pixelScale, ShakeMove& out) {
    const double amp = e.p("amplitude", t, 10) * pixelScale, rot = e.p("rotation", t, 1) * kDeg;
    if (std::fabs(amp) < 1e-3 && std::fabs(rot) < 1e-6) return false;
    const double speed = std::max(0.0, e.p("speed", t, 50)) / 100 * 0.35;  // noise cycles per frame
    const uint32_t seed = uint32_t(std::lround(e.p("seed", t, 0)));
    const double s = double(t) * speed;
    out.ox = amp * fbm(s, 0.5, 0, 3, seed * 3 + 1), out.oy = amp * fbm(s, 1.5, 0, 3, seed * 3 + 2);
    out.angle = rot * fbm(s, 2.5, 0, 3, seed * 3 + 3);
    const double W = w, H = h;
    // Zoomed in just enough that the frame's edges never show.
    out.zoom = 1;
    if (e.p("zoom", t, 1) > 0.5) out.zoom = 1 + 2 * std::fabs(amp) / std::min(W, H) + std::sin(std::fabs(rot)) * (W + H) / std::min(W, H);
    return true;
}

void cameraShake(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    ShakeMove m;
    if (!cameraShakeMove(e, t, img.width, img.height, pixelScale, m)) return;
    const double ox = m.ox, oy = m.oy, zoom = m.zoom;
    const double W = img.width, H = img.height, cx = W / 2, cy = H / 2;
    const double c = std::cos(-m.angle), sn = std::sin(-m.angle);
    remap(img, Edge::Clamp, [&](double x, double y, double& sx, double& sy) {
        const double rx = (x - cx - ox) / zoom, ry = (y - cy - oy) / zoom;
        sx = cx + rx * c - ry * sn;
        sy = cy + rx * sn + ry * c;
        return true;
    });
}

bool lensFlareGhosts(int lens, FlareGhosts& out) {
    struct Ghost {
        double at, radius, strength;
        float rgb[3];
    };
    static const Ghost kZoom[] = {{0.45, 0.035, 0.10, {0.6f, 1.0f, 0.6f}}, {0.75, 0.09, 0.06, {0.7f, 0.5f, 1.0f}}, {1.25, 0.025, 0.14, {1.0f, 0.8f, 0.4f}},
                                  {1.55, 0.13, 0.05, {0.5f, 0.8f, 1.0f}}, {1.9, 0.06, 0.08, {1.0f, 0.5f, 0.6f}},  {2.3, 0.17, 0.04, {0.6f, 1.0f, 0.8f}}};
    static const Ghost kPrime[] = {{0.6, 0.05, 0.08, {0.8f, 0.9f, 1.0f}}, {1.3, 0.08, 0.06, {1.0f, 0.85f, 0.6f}}, {2.0, 0.12, 0.05, {0.7f, 1.0f, 0.8f}}};
    static const Ghost kAnamorphic[] = {{0.5, 0.05, 0.08, {0.4f, 0.6f, 1.0f}}, {1.4, 0.09, 0.06, {0.5f, 0.7f, 1.0f}}, {2.1, 0.14, 0.04, {0.4f, 0.5f, 1.0f}}};
    lens = std::clamp(lens, 0, 3);
    const Ghost* ghosts = lens == 0 ? kZoom : lens == 3 ? kAnamorphic : kPrime;
    out.count = lens == 0 ? 6 : 3;
    for (int k = 0; k < out.count; ++k) {
        out.at[k] = ghosts[k].at, out.radius[k] = ghosts[k].radius, out.strength[k] = ghosts[k].strength;
        std::copy(ghosts[k].rgb, ghosts[k].rgb + 3, out.rgb[k]);
    }
    return true;
}

void lensFlare(const Effect& e, FrameTime t, Image& img) {
    const int W = img.width, H = img.height;
    if (W <= 0 || H <= 0) return;
    const double px = e.p("pos_x", t, 0.3) * W, py = e.p("pos_y", t, 0.3) * H;
    const double bright = std::max(0.0, e.p("brightness", t, 100) / 100), ghostAmt = std::max(0.0, e.p("ghosts", t, 100) / 100);
    const int lens = std::clamp(wholeInt(e.p("lens", t, 0)), 0, 3);  // 50-300mm zoom, 35mm prime, 105mm prime, anamorphic
    const float tint[3] = {float(e.p("color.r", t, 1.0)), float(e.p("color.g", t, 0.9)), float(e.p("color.b", t, 0.75))};
    if (bright <= 0) return;
    const double R = std::hypot(W, H) / 2, cx = W / 2.0, cy = H / 2.0;
    // Ghosts: discs along the line from the light through the centre, at these fractions of the way.
    FlareGhosts ghosts;
    lensFlareGhosts(lens, ghosts);
    const int spokes = lens == 1 ? 6 : lens == 2 ? 8 : 4;
    parallelRows(H, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            for (int x = 0; x < W; ++x, p += 4) {
                const double dx = x + 0.5 - px, dy = y + 0.5 - py, d = std::hypot(dx, dy) / R;
                double light[3] = {0, 0, 0};
                // The core and its halo.
                const double core = 1.6 * std::exp(-(d / 0.025) * (d / 0.025)) + 0.35 * std::exp(-d / 0.1);
                for (int c = 0; c < 3; ++c) light[c] += core * (c == 0 ? 1.0 : 0.5 + 0.5 * tint[c] / std::max(0.01f, tint[0]));
                if (lens == 3) {
                    // A long horizontal streak, blue.
                    const double streak = std::exp(-(dy / (0.006 * R)) * (dy / (0.006 * R))) * std::exp(-std::fabs(dx) / (0.8 * R));
                    light[0] += 0.25 * streak, light[1] += 0.45 * streak, light[2] += 0.9 * streak;
                } else {
                    // A star of rays, fading with distance.
                    const double a = std::atan2(dy, dx);
                    const double ray = std::pow(std::fabs(std::cos(spokes * 0.5 * a)), lens == 0 ? 60.0 : 120.0) * std::exp(-d / (lens == 0 ? 0.25 : 0.35));
                    for (int c = 0; c < 3; ++c) light[c] += 0.5 * ray;
                }
                if (lens == 0) {
                    // The zoom's rainbow ring: each colour at a slightly different radius.
                    for (int c = 0; c < 3; ++c) {
                        const double ring = (d - (0.33 + 0.012 * c)) / 0.012;
                        light[c] += 0.07 * std::exp(-ring * ring);
                    }
                }
                for (int k = 0; k < ghosts.count; ++k) {
                    const double gx = px + (cx - px) * ghosts.at[k], gy = py + (cy - py) * ghosts.at[k];  // 1 = the centre, 2 = opposite the light
                    double gd = std::hypot((x + 0.5 - gx) / (lens == 3 ? 1.6 : 1.0), y + 0.5 - gy) / R / ghosts.radius[k];
                    if (gd >= 1.15) continue;
                    // A soft-edged disc, a little brighter at its rim.
                    const double disc = (1 - std::clamp((gd - 0.85) / 0.3, 0.0, 1.0)) * (0.7 + 0.3 * std::min(1.0, gd));
                    for (int c = 0; c < 3; ++c) light[c] += ghostAmt * ghosts.strength[k] * disc * ghosts.rgb[k][c];
                }
                double lum = 0;
                for (int c = 0; c < 3; ++c) {
                    const float add = float(bright * light[c] * tint[c]);
                    p[c] += add;
                    lum = std::max(lum, double(add));
                }
                p[3] = std::min(1.0f, p[3] + float(lum));  // light shows on transparent areas too
            }
        }
    });
}

// ---- Radial Blur ----------------------------------------------------------------------

bool radialBlurSetup(const Effect& e, FrameTime t, int w, int h, RadialBlur& out) {
    out.cx = float(e.p("center_x", t, 0.5) * w), out.cy = float(e.p("center_y", t, 0.5) * h);
    out.zoom = float(std::clamp(e.p("zoom", t, 20) / 100, 0.0, 1.0));
    out.spin = float(std::clamp(e.p("spin", t, 0), 0.0, 180.0) * kDeg);
    if (!std::isfinite(out.cx) || !std::isfinite(out.cy)) out.cx = w * 0.5f, out.cy = h * 0.5f;
    return w > 0 && h > 0 && (out.zoom > 0 || out.spin > 0);
}

void radialBlur(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    (void)pixelScale;  // (its reach is a share of each pixel's distance from the centre, the same at any size)
    RadialBlur s;
    if (!radialBlurSetup(e, t, img.width, img.height, s)) return;
    // How far in and round each sample is, for every number of them a pixel can have (1 to 64), one after another.
    struct Way {
        float scale, cos, sin;
    };
    std::vector<Way> ways;
    for (int taps = 1; taps <= 64; ++taps)
        for (int k = 0; k < taps; ++k) {
            const float f = taps > 1 ? float(k) / float(taps - 1) : 0.0f;
            const float ang = taps > 1 ? s.spin * (f - 0.5f) : 0.0f;
            ways.push_back({1 - s.zoom * f, std::cos(ang), std::sin(ang)});
        }
    const Image src = img;
    parallelRows(img.height, [&](int y0, int y1) {
        inStretches(img.width, y0, y1, [&](int x0, int x1, int y) {
            float* p = img.at(x0, y);
            for (int x = x0; x < x1; ++x, p += 4) {
                // As Zoom Blur and Spin smear their pictures: samples one every 1.5 px of the way the pixel's smear
                // reaches (towards the centre by `zoom` of the way, and turned through `spin` either side).
                const float fx = float(x) + 0.5f - s.cx, fy = float(y) + 0.5f - s.cy;
                const float d = std::sqrt(fx * fx + fy * fy);
                const float zr = s.zoom * d, sr = s.spin * d;
                const int taps = std::clamp(int(std::sqrt(zr * zr + sr * sr) / 1.5f) + 1, 1, 64);
                Float4 acc = all4(0);
                const Way* way = &ways[size_t(taps * (taps - 1) / 2)];
                for (int k = 0; k < taps; ++k) {
                    const auto [sc, cs, sn] = way[k];
                    acc += sample4(src, s.cx + (fx * cs - fy * sn) * sc, s.cy + (fx * sn + fy * cs) * sc, Edge::Transparent);
                }
                store4(p, acc / all4(float(taps)));
            }
        });
    });
}

// ---- Light Rays ----------------------------------------------------------------------

RayShadowGrid rayShadowGrid(int W, int H) {
    RayShadowGrid g;
    g.shrink = std::min(1.0, 320.0 / std::max(1, std::max(W, H)));
    g.tw = std::max(1, int(std::lround(W * g.shrink))), g.th = std::max(1, int(std::lround(H * g.shrink)));
    for (int x = 0; x < g.tw; ++x) {
        const int a = std::min(W - 1, int(x / g.shrink));
        g.x0.push_back(a), g.x1.push_back(std::max(a + 1, std::min(W, int((x + 1) / g.shrink))));
    }
    for (int y = 0; y < g.th; ++y) {
        const int a = std::min(H - 1, int(y / g.shrink));
        g.y0.push_back(a), g.y1.push_back(std::max(a + 1, std::min(H, int((y + 1) / g.shrink))));
    }
    return g;
}

void lightRays(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    (void)pixelScale;  // (the rays' reach is a share of the way to the centre, the same at any size)
    const int W = img.width, H = img.height;
    if (W <= 0 || H <= 0) return;
    const bool follow = e.p("follow", t, 0) > 0.5;
    double cx = e.p("pos_x", t, 0.5) * W, cy = e.p("pos_y", t, 0.25) * H;
    if (follow) {
        const MaskBox box = maskBox(e, t);
        cx = box.x * W, cy = box.y * H;
    }
    cx = std::clamp(std::isfinite(cx) ? cx : W / 2.0, -4.0 * W, 5.0 * W), cy = std::clamp(std::isfinite(cy) ? cy : H / 2.0, -4.0 * H, 5.0 * H);
    const double threshold = std::max(0.0, e.p("threshold", t, 0.8)), intensity = std::max(0.0, e.p("intensity", t, 1.0));
    const double length = std::clamp(e.p("length", t, 60) / 100, 0.0, 1.0), decay = std::clamp(e.p("decay", t, 50) / 100, 0.0, 1.0);
    const double block = std::clamp(e.p("block", t, 0) / 100, 0.0, 1.0);
    const float tint[3] = {float(e.p("color.r", t, 1.0)), float(e.p("color.g", t, 0.95)), float(e.p("color.b", t, 0.85))};
    if (intensity <= 0 || length <= 0) return;
    // The light: what is above the threshold, tinted.
    Image rays(W, H);
    bool any = false;
    for (int y = 0; y < H; ++y) {
        const float* p = img.row(y);
        float* q = rays.row(y);
        for (int x = 0; x < W; ++x, p += 4, q += 4) {
            const float a = p[3];
            const double l = a > 0 ? lumaOf(p) / a : 0.0;
            const double k = std::isfinite(l) && l > threshold ? (l - threshold) / l : 0.0;
            for (int c = 0; c < 3; ++c) q[c] = k > 0 ? float(p[c] * k * tint[c]) : 0.0f;
            q[3] = 0;
            any = any || k > 0;
        }
    }
    if (!any) return;
    // Three passes of eight samples along the line to the centre, each pass's spacing eight times the last, so
    // together they reach `length` of the way; nearer samples count more as `decay` rises.
    constexpr int kSamples = 8, kPasses = 3;
    const double first = length / (std::pow(double(kSamples), kPasses) - 1);
    const double rate = decay * 6 / length;  // (at full decay, light from the far end is e^-6 of light from beside)
    for (int pass = 0; pass < kPasses; ++pass) {
        const double step = first * std::pow(double(kSamples), pass);
        double w[kSamples], sum = 0;
        for (int j = 0; j < kSamples; ++j) sum += w[j] = std::exp(-rate * j * step);
        for (double& v : w) v /= sum;
        const Image from = rays;
        parallelRows(H, [&](int y0, int y1) {
            float s[4];
            inStretches(W, y0, y1, [&](int x0, int x1, int y) {
                float* q = rays.at(x0, y);
                for (int x = x0; x < x1; ++x, q += 4) {
                    double acc[3] = {0, 0, 0};
                    const double px = x + 0.5, py = y + 0.5;
                    for (int j = 0; j < kSamples; ++j) {
                        const double f = j * step;
                        sample(from, px + (cx - px) * f, py + (cy - py) * f, s, Edge::Transparent);
                        for (int c = 0; c < 3; ++c) acc[c] += w[j] * s[c];
                    }
                    for (int c = 0; c < 3; ++c) q[c] = float(acc[c]);
                }
            });
        });
    }
    // Shadows Block Rays: how much light gets through from the centre's side, the darker parts on the way taking it
    // (each 1/160 of the frame's longer side of a thing below the threshold lets through 1 - block of it).
    std::vector<float> through;
    int tw = 0, th = 0;
    if (block > 0) {
        // (worked out on a small copy: it changes slowly)
        const RayShadowGrid grid = rayShadowGrid(W, H);
        const double shrink = grid.shrink;
        tw = grid.tw, th = grid.th;
        std::vector<float> pass(size_t(tw) * size_t(th));
        parallelRows(th, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < tw; ++x) {
                    // (the average of the pixels it covers, so a thin dark thing is not missed)
                    const int ax = grid.x0[size_t(x)], bx = grid.x1[size_t(x)], ay = grid.y0[size_t(y)], by = grid.y1[size_t(y)];
                    double sum = 0;
                    for (int sy = ay; sy < by; ++sy)
                        for (int sx = ax; sx < bx; ++sx) {
                            const float* p = img.at(sx, sy);
                            const double l = p[3] > 0 ? lumaOf(p) / p[3] : 0.0;
                            sum += std::isfinite(l) ? std::clamp(l / std::max(threshold, 1e-3), 0.0, 1.0) : 1.0;
                        }
                    pass[size_t(y) * size_t(tw) + size_t(x)] = float(1 - block * (1 - sum / ((bx - ax) * (by - ay))));
                }
        });
        through.assign(pass.size(), 1.0f);
        const double scx = cx * shrink, scy = cy * shrink;
        parallelRows(th, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < tw; ++x) {
                    const double px = x + 0.5, py = y + 0.5, reach = std::hypot(scx - px, scy - py) * length;
                    const int steps = std::max(1, int(std::ceil(reach)));
                    double logT = 0;
                    for (int j = 1; j <= steps; ++j) {  // (from beside the pixel: the near side of a dark thing is lit)
                        const double f = length * j / steps;
                        const double qx = px + (scx - px) * f, qy = py + (scy - py) * f;
                        if (!(qx >= 0 && qy >= 0 && qx < tw && qy < th)) break;
                        // (bilinear between the small copy's pixels, so the march does not jump from one to the next; each
                        // 1/160 of the frame's longer side taking its share, at any size)
                        const double fx = std::clamp(qx - 0.5, 0.0, tw - 1.0), fy = std::clamp(qy - 0.5, 0.0, th - 1.0);
                        const int x0 = int(fx), y0p = int(fy), x1 = std::min(tw - 1, x0 + 1), y1p = std::min(th - 1, y0p + 1);
                        const double ax = fx - x0, ay = fy - y0p;
                        auto at = [&](int xi, int yi) { return double(pass[size_t(yi) * size_t(tw) + size_t(xi)]); };
                        const double v = (at(x0, y0p) * (1 - ax) + at(x1, y0p) * ax) * (1 - ay) + (at(x0, y1p) * (1 - ax) + at(x1, y1p) * ax) * ay;
                        logT += std::log(std::max(1e-4, v)) * (reach / steps) / std::max(tw, th) * 160;
                    }
                    through[size_t(y) * size_t(tw) + size_t(x)] = float(std::exp(logT));
                }
        });
    }
    parallelRows(H, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            const float* q = rays.row(y);
            for (int x = 0; x < W; ++x, p += 4, q += 4) {
                float k = float(intensity);
                if (!through.empty()) {
                    // (bilinear from the small copy)
                    const double fx = std::clamp((x + 0.5) * tw / W - 0.5, 0.0, tw - 1.0), fy = std::clamp((y + 0.5) * th / H - 0.5, 0.0, th - 1.0);
                    const int x0 = int(fx), y0 = int(fy), x1 = std::min(tw - 1, x0 + 1), y1 = std::min(th - 1, y0 + 1);
                    const double ax = fx - x0, ay = fy - y0;
                    auto at = [&](int xi, int yi) { return double(through[size_t(yi) * size_t(tw) + size_t(xi)]); };
                    k *= float((at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) + (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay);
                }
                float most = 0;
                for (int c = 0; c < 3; ++c) {
                    const float add = q[c] * k;
                    p[c] += add;
                    most = std::max(most, add);
                }
                p[3] = std::min(1.0f, p[3] + most);  // light shows on transparent areas too
            }
        }
    });
}

// ---- Aperture Glare ----------------------------------------------------------------------

namespace {

using Cf = std::complex<float>;

// The aperture's transform: kApN square, the aperture kApR pixels in radius (its corners'), centred on the origin.
constexpr int kApN = 1024;
constexpr double kApR = 32;
constexpr double kBinsPerLambdaOverD = kApN / (2 * kApR);

int nextPow2(int n) {
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

// A 2D transform in place of an n x n grid, rows then columns (unscaled both ways).
void fft2(std::vector<Cf>& a, int n, bool inverse) {
    parallelRows(n, [&](int y0, int y1) {
        std::vector<Cf> row(static_cast<size_t>(n));
        for (int y = y0; y < y1; ++y) {
            std::copy_n(a.begin() + std::ptrdiff_t(y) * n, n, row.begin());
            fftInPlace(row, inverse);
            std::copy(row.begin(), row.end(), a.begin() + std::ptrdiff_t(y) * n);
        }
    });
    parallelRows(n, [&](int x0, int x1) {
        std::vector<Cf> col(static_cast<size_t>(n));
        for (int x = x0; x < x1; ++x) {
            for (int y = 0; y < n; ++y) col[size_t(y)] = a[size_t(y) * size_t(n) + size_t(x)];
            fftInPlace(col, inverse);
            for (int y = 0; y < n; ++y) a[size_t(y) * size_t(n) + size_t(x)] = col[size_t(y)];
        }
    });
}

// Whether a point (in units of the corners' radius) is inside the aperture.
bool insideAperture(const ApertureShape& a, double x, double y) {
    const double r = std::hypot(x, y);
    if (r > 1) return false;
    const int n = std::max(3, a.blades);
    const double sector = 2 * M_PI / n;
    double angle = std::fmod(std::atan2(y, x) + 2 * M_PI, sector);
    const double polygon = std::cos(M_PI / n) / std::cos(angle - M_PI / n);  // the straight blade's distance
    return r <= polygon + std::clamp(a.rounding, 0.0, 1.0) * (1 - polygon);
}

// The aperture's Fourier transform (kApN square, bins wrapped), for its blades and rounding (the rotation turns the
// pattern, so it is left to sampling). Kept for the last few shapes.
std::shared_ptr<const std::vector<Cf>> apertureTransform(const ApertureShape& shape) {
    ApertureShape key = shape;
    key.rotation = 0;
    key.blades = std::max(3, key.blades);
    key.rounding = std::round(std::clamp(key.rounding, 0.0, 1.0) * 1000) / 1000;
    static std::mutex lock, building;
    static std::vector<std::pair<ApertureShape, std::shared_ptr<const std::vector<Cf>>>> kept;
    auto find = [&]() -> std::shared_ptr<const std::vector<Cf>> {
        const std::lock_guard<std::mutex> g(lock);
        for (const auto& [k, v] : kept)
            if (k == key) return v;
        return nullptr;
    };
    if (auto found = find()) return found;
    // (one built at a time, so threads wanting the same one wait for it rather than each making it)
    const std::lock_guard<std::mutex> one(building);
    if (auto found = find()) return found;
    auto grid = std::make_shared<std::vector<Cf>>(size_t(kApN) * kApN, Cf(0, 0));
    // The opening, 4 x 4 samples a pixel at its edge.
    const int reach = int(std::ceil(kApR)) + 1;
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x) {
            int in = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx)
                    in += insideAperture(key, (x - 0.375 + 0.25 * sx) / kApR, (y - 0.375 + 0.25 * sy) / kApR);
            if (in) (*grid)[size_t((y + kApN) % kApN) * kApN + size_t((x + kApN) % kApN)] = Cf(float(in / 16.0), 0);
        }
    fft2(*grid, kApN, false);
    const std::lock_guard<std::mutex> g(lock);
    kept.insert(kept.begin(), {key, grid});
    if (kept.size() > 4) kept.pop_back();
    return grid;
}

// The transform at a fractional bin (bilinear on the complex amplitude: its zeros fall between bins), 0 beyond.
Cf transformAt(const std::vector<Cf>& f, double u, double v) {
    const double edge = kApN / 2.0 - 2;
    if (std::fabs(u) >= edge || std::fabs(v) >= edge) return 0;
    const int u0 = int(std::floor(u)), v0 = int(std::floor(v));
    const float au = float(u - u0), av = float(v - v0);
    auto at = [&](int i, int j) { return f[size_t((j + kApN) % kApN) * kApN + size_t((i + kApN) % kApN)]; };
    return (at(u0, v0) * (1 - au) + at(u0 + 1, v0) * au) * (1 - av) + (at(u0, v0 + 1) * (1 - au) + at(u0 + 1, v0 + 1) * au) * av;
}

// CIE 1931 colour matching functions (the multi-lobe Gaussian fit of Wyman, Sloan and Shirley, 2013).
void cieXyz(double nm, double xyz[3]) {
    auto g = [nm](double mu, double s1, double s2) {
        const double d = (nm - mu) / (nm < mu ? s1 : s2);
        return std::exp(-0.5 * d * d);
    };
    xyz[0] = 1.056 * g(599.8, 37.9, 31.0) + 0.362 * g(442.0, 16.0, 26.7) - 0.065 * g(501.1, 20.4, 26.2);
    xyz[1] = 0.821 * g(568.8, 46.9, 40.5) + 0.286 * g(530.9, 16.3, 31.1);
    xyz[2] = 1.217 * g(437.0, 11.8, 36.0) + 0.681 * g(459.0, 26.0, 13.8);
}

struct GlareKernel {
    ApertureShape shape;
    int radius = 0, fftSize = 0;
    std::vector<Cf> spectrum[3];  // each channel's kernel transformed, fftSize square
    // The spectra as the GPU reads them (GlareSetup::spectra), made the first time it does.
    mutable std::once_flag gpuOnce;
    mutable std::shared_ptr<const std::vector<float>> gpu;
};

// The kernel transformed for convolving at `fftSize`, kept for the last few.
std::shared_ptr<const GlareKernel> glareKernel(const ApertureShape& shape, int radius, int fftSize) {
    static std::mutex lock, building;
    static std::vector<std::shared_ptr<const GlareKernel>> kept;
    auto find = [&]() -> std::shared_ptr<const GlareKernel> {
        const std::lock_guard<std::mutex> g(lock);
        for (const auto& k : kept)
            if (k->shape == shape && k->radius == radius && k->fftSize == fftSize) return k;
        return nullptr;
    };
    if (auto found = find()) return found;
    const std::lock_guard<std::mutex> one(building);
    if (auto found = find()) return found;
    auto k = std::make_shared<GlareKernel>();
    k->shape = shape, k->radius = radius, k->fftSize = fftSize;
    const std::vector<float> rgb = apertureKernel(shape, radius);
    const int size = 2 * radius + 1;
    for (int c = 0; c < 3; ++c) {
        std::vector<Cf>& s = k->spectrum[c];
        s.assign(size_t(fftSize) * fftSize, Cf(0, 0));
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                s[size_t((y - radius + fftSize) % fftSize) * fftSize + size_t((x - radius + fftSize) % fftSize)] =
                    Cf(rgb[(size_t(y) * size + size_t(x)) * 3 + size_t(c)], 0);
        fft2(s, fftSize, false);
    }
    const std::lock_guard<std::mutex> g(lock);
    kept.insert(kept.begin(), k);
    // (kept to about 256 MB)
    size_t bytes = 0;
    for (size_t i = 0; i < kept.size(); ++i) {
        // (and the copy the GPU reads, as if it were made: eight floats a texel)
        const size_t texels = size_t(kept[i]->fftSize) * size_t(kept[i]->fftSize);
        bytes += 3 * texels * sizeof(Cf) + texels * 8 * sizeof(float);
        if (i > 0 && bytes > (size_t(256) << 20)) {
            kept.resize(i);
            break;
        }
    }
    return k;
}

}  // namespace

std::vector<double> apertureDiffraction(const ApertureShape& a, double nm, int size, double perLambdaOverD) {
    size = std::max(1, size | 1);
    std::vector<double> out(size_t(size) * size, 0.0);
    const auto f = apertureTransform(a);
    const double scale = kBinsPerLambdaOverD / std::max(1e-6, perLambdaOverD) * (550.0 / nm);  // bins a pixel
    const int ss = std::clamp(int(std::ceil(scale)), 1, 4);  // (samples a pixel each way, where bins are finer than pixels)
    const double cs = std::cos(-a.rotation * kDeg), sn = std::sin(-a.rotation * kDeg), half = size / 2;
    parallelRows(size, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < size; ++x) {
                double sum = 0;
                for (int sy = 0; sy < ss; ++sy)
                    for (int sx = 0; sx < ss; ++sx) {
                        const double dx = x - half + (sx + 0.5) / ss - 0.5, dy = y - half + (sy + 0.5) / ss - 0.5;
                        sum += std::norm(transformAt(*f, (dx * cs - dy * sn) * scale, (dx * sn + dy * cs) * scale));
                    }
                out[size_t(y) * size + size_t(x)] = sum;
            }
    });
    double total = 0;
    for (double v : out) total += v;
    if (total > 0)
        for (double& v : out) v /= total;
    return out;
}

std::vector<float> apertureKernel(const ApertureShape& a, int radius) {
    radius = std::max(1, radius);
    const int size = 2 * radius + 1;
    std::vector<double> rgb(size_t(size) * size * 3, 0.0);
    // Eight wavelengths of equal energy, each into linear Rec.709 (its negative parts dropped).
    for (int i = 0; i < 8; ++i) {
        const double nm = 400 + 300.0 * i / 7;
        double xyz[3];
        cieXyz(nm, xyz);
        const double w[3] = {std::max(0.0, 3.2406 * xyz[0] - 1.5372 * xyz[1] - 0.4986 * xyz[2]),
                             std::max(0.0, -0.9689 * xyz[0] + 1.8758 * xyz[1] + 0.0415 * xyz[2]),
                             std::max(0.0, 0.0557 * xyz[0] - 0.2040 * xyz[1] + 1.0570 * xyz[2])};
        const std::vector<double> pattern = apertureDiffraction(a, nm, size, radius / 20.0);
        for (size_t k = 0; k < pattern.size(); ++k)
            for (int c = 0; c < 3; ++c) rgb[k * 3 + size_t(c)] += w[c] * pattern[k];
    }
    // (round: the transform reaches every wavelength's pattern out to the radius, not into the square's corners)
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            if (std::hypot(x - radius, y - radius) > radius + 0.5)
                for (int c = 0; c < 3; ++c) rgb[(size_t(y) * size + size_t(x)) * 3 + size_t(c)] = 0;
    std::vector<float> out(rgb.size());
    for (int c = 0; c < 3; ++c) {
        double total = 0;
        for (size_t k = size_t(c); k < rgb.size(); k += 3) total += rgb[k];
        for (size_t k = size_t(c); k < rgb.size(); k += 3) out[k] = float(total > 0 ? rgb[k] / total : 0);
        // (what float rounding left over goes to the centre, so each channel sums to 1)
        double sum = 0;
        for (size_t k = size_t(c); k < out.size(); k += 3) sum += out[k];
        out[(size_t(radius) * size + size_t(radius)) * 3 + size_t(c)] += float(1 - sum);
    }
    return out;
}

namespace {

// The settings both draw from: the shape, the shrink f and the kernel's radius at that size.
bool glareSettings(const Effect& e, FrameTime t, double pixelScale, double& threshold, double& intensity, ApertureShape& shape, int& f,
                   int& radius) {
    threshold = std::max(0.0, e.p("threshold", t, 1.0)), intensity = std::max(0.0, e.p("intensity", t, 1.0));
    shape.blades = std::clamp(int(std::lround(e.p("blades", t, 6))), 3, 16);
    shape.rounding = std::round(std::clamp(e.p("rounding", t, 0) / 100, 0.0, 1.0) * 100) / 100;
    // (the pattern repeats every 360 / blades degrees, so a turn by a whole step makes the same kernel)
    const double step = shape.rounding >= 1 ? 360.0 : 360.0 / shape.blades;
    shape.rotation = std::round(std::fmod(std::fmod(e.p("rotation", t, 0), step) + step, step) * 10) / 10;
    // On a picture with more pixels than the sequence (a large layer scaled down) the glare is worked out on a picture
    // f times smaller each way, so that its kernel stays as small as at twice the sequence's size, and drawn back up.
    f = pixelScale > 2 ? int(std::ceil(pixelScale / 2 - 1e-9)) : 1;
    radius = std::max(2, int(std::lround(std::clamp(e.p("size", t, 200), 10.0, 600.0) * pixelScale / f)));
    return intensity > 0;
}

}  // namespace

bool apertureGlareSetup(const Effect& e, FrameTime t, int W, int H, double pixelScale, GlareSetup& out) {
    ApertureShape shape;
    if (W <= 0 || H <= 0 || !glareSettings(e, t, pixelScale, out.threshold, out.intensity, shape, out.f, out.radius)) return false;
    out.GW = (W + out.f - 1) / out.f, out.GH = (H + out.f - 1) / out.f;
    const int K = 2 * out.radius + 1;
    out.M = nextPow2(K + std::max(K / 2, 128)), out.T = out.M - K + 1;
    const auto kernel = glareKernel(shape, out.radius, out.M);
    std::call_once(kernel->gpuOnce, [&] {
        const int M = out.M;
        auto rows = std::make_shared<std::vector<float>>(size_t(M) * size_t(M) * 8);
        for (size_t i = 0; i < size_t(M) * size_t(M); ++i) {
            float* a = &(*rows)[i * 4];
            float* b = &(*rows)[(size_t(M) * size_t(M) + i) * 4];
            a[0] = kernel->spectrum[0][i].real(), a[1] = kernel->spectrum[0][i].imag();
            a[2] = kernel->spectrum[1][i].real(), a[3] = kernel->spectrum[1][i].imag();
            b[0] = kernel->spectrum[2][i].real(), b[1] = kernel->spectrum[2][i].imag();
        }
        kernel->gpu = std::move(rows);
    });
    out.spectra = kernel->gpu;
    static std::mutex twiddleLock;
    static std::vector<std::pair<int, std::shared_ptr<const std::vector<float>>>> twiddles;
    {
        const std::lock_guard<std::mutex> g(twiddleLock);
        for (const auto& [n, tw] : twiddles)
            if (n == out.M) out.twiddles = tw;
        if (!out.twiddles) {
            // (exp(-2 pi i k / M) for k < M / 2, as fftInPlace's table, in floats)
            auto tw = std::make_shared<std::vector<float>>(size_t(out.M / 2) * 4, 0.0f);
            for (int k = 0; k < out.M / 2; ++k) {
                const Cf w = Cf(std::polar(1.0, -2 * M_PI * double(k) / double(out.M)));
                (*tw)[size_t(k) * 4] = w.real(), (*tw)[size_t(k) * 4 + 1] = w.imag();
            }
            twiddles.insert(twiddles.begin(), {out.M, tw});
            if (twiddles.size() > 4) twiddles.pop_back();
            out.twiddles = tw;
        }
    }
    return true;
}

void apertureGlare(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const int W = img.width, H = img.height;
    if (W <= 0 || H <= 0) return;
    double threshold = 0, intensity = 0;
    ApertureShape shape;
    int f = 1, radius = 2;
    if (!glareSettings(e, t, pixelScale, threshold, intensity, shape, f, radius)) return;
    // The highlights: the light above the threshold.
    std::vector<float> bright(size_t(W) * H * 3, 0.0f);
    bool any = false;
    for (int y = 0; y < H; ++y) {
        const float* p = img.row(y);
        for (int x = 0; x < W; ++x, p += 4) {
            const float a = p[3];
            const double l = a > 0 ? lumaOf(p) / a : 0.0;
            if (!std::isfinite(l) || !(l > threshold)) continue;
            const double k = (l - threshold) / l;
            for (int c = 0; c < 3; ++c) bright[(size_t(y) * W + size_t(x)) * 3 + size_t(c)] = float(p[c] * k);
            any = true;
        }
    }
    if (!any) return;
    if (f > 1) {
        const int w = (W + f - 1) / f, h = (H + f - 1) / f;
        std::vector<float> small(size_t(w) * size_t(h) * 3, 0.0f);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                for (int c = 0; c < 3; ++c)
                    small[(size_t(y / f) * size_t(w) + size_t(x / f)) * 3 + size_t(c)] += bright[(size_t(y) * W + size_t(x)) * 3 + size_t(c)];
        // (each the mean of what it covers: the edges' blocks cover fewer pixels)
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float n = float((std::min(W, (x + 1) * f) - x * f) * (std::min(H, (y + 1) * f) - y * f));
                for (int c = 0; c < 3; ++c) small[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)] /= n;
            }
        bright = std::move(small);
    }
    const int GW = (W + f - 1) / f, GH = (H + f - 1) / f;  // (the glare's own picture)
    // Convolved by FFT in tiles (overlap-add): red and green as one complex picture, blue as another.
    const int K = 2 * radius + 1, M = nextPow2(K + std::max(K / 2, 128)), T = M - K + 1;
    const auto kernel = glareKernel(shape, radius, M);
    std::vector<float> glare(size_t(GW) * GH * 3, 0.0f);
    std::vector<Cf> rg(size_t(M) * M), b(size_t(M) * M), out(size_t(M) * M);
    for (int ty = 0; ty < GH; ty += T)
        for (int tx = 0; tx < GW; tx += T) {
            const int tw = std::min(T, GW - tx), th = std::min(T, GH - ty);
            bool lit = false;
            std::fill(rg.begin(), rg.end(), Cf(0, 0));
            std::fill(b.begin(), b.end(), Cf(0, 0));
            for (int y = 0; y < th; ++y)
                for (int x = 0; x < tw; ++x) {
                    const float* s = &bright[(size_t(ty + y) * GW + size_t(tx + x)) * 3];
                    rg[size_t(y) * M + size_t(x)] = Cf(s[0], s[1]);
                    b[size_t(y) * M + size_t(x)] = Cf(s[2], 0);
                    lit = lit || s[0] > 0 || s[1] > 0 || s[2] > 0;
                }
            if (!lit) continue;
            fft2(rg, M, false);
            fft2(b, M, false);
            // Each half of rg's transform from its symmetry, through its own channel's kernel.
            for (int v = 0; v < M; ++v)
                for (int u = 0; u < M; ++u) {
                    const size_t i = size_t(v) * M + size_t(u), j = size_t((M - v) % M) * M + size_t((M - u) % M);
                    const Cf r = (rg[i] + std::conj(rg[j])) * 0.5f, g = (rg[i] - std::conj(rg[j])) * Cf(0, -0.5f);
                    out[i] = r * kernel->spectrum[0][i] + Cf(0, 1) * g * kernel->spectrum[1][i];
                    b[i] *= kernel->spectrum[2][i];
                }
            fft2(out, M, true);
            fft2(b, M, true);
            const float norm = 1.0f / (float(M) * float(M));
            for (int y = -radius; y < th + radius; ++y) {
                const int oy = ty + y;
                if (oy < 0 || oy >= GH) continue;
                for (int x = -radius; x < tw + radius; ++x) {
                    const int ox = tx + x;
                    if (ox < 0 || ox >= GW) continue;
                    const size_t i = size_t((y + M) % M) * M + size_t((x + M) % M);
                    float* g = &glare[(size_t(oy) * GW + size_t(ox)) * 3];
                    g[0] += out[i].real() * norm, g[1] += out[i].imag() * norm, g[2] += b[i].real() * norm;
                }
            }
        }
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            for (int x = 0; x < img.width; ++x, p += 4) {
                float g[3];
                if (f == 1) {
                    std::copy_n(&glare[(size_t(y) * GW + size_t(x)) * 3], 3, g);
                } else {  // (drawn back up between the small picture's pixels)
                    const double sx = std::clamp((x + 0.5) / f - 0.5, 0.0, double(GW - 1)), sy = std::clamp((y + 0.5) / f - 0.5, 0.0, double(GH - 1));
                    const int x0 = int(sx), y0g = int(sy), x1 = std::min(GW - 1, x0 + 1), y1g = std::min(GH - 1, y0g + 1);
                    const float fx = float(sx - x0), fy = float(sy - y0g);
                    for (int c = 0; c < 3; ++c) {
                        auto at = [&](int gx, int gy) { return glare[(size_t(gy) * GW + size_t(gx)) * 3 + size_t(c)]; };
                        g[c] = (at(x0, y0g) * (1 - fx) + at(x1, y0g) * fx) * (1 - fy) + (at(x0, y1g) * (1 - fx) + at(x1, y1g) * fx) * fy;
                    }
                }
                float most = 0;
                for (int c = 0; c < 3; ++c) {
                    const float add = std::max(0.0f, g[c]) * float(intensity);  // (FFT rounding can dip below 0)
                    p[c] += add;
                    most = std::max(most, add);
                }
                p[3] = std::min(1.0f, p[3] + most);
            }
        }
    });
}

}  // namespace montage::sfx
