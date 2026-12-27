#include "FilmLook.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#include "Processing.h"
#include "media/Sample4.h"

namespace montage {

namespace {

uint32_t mix(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

// Smooth noise in time, -1..1: sines at unrelated rates, so it never visibly repeats.
double wander(double t, double seed) {
    return (std::sin(t * 0.37 + seed) * 0.5 + std::sin(t * 0.91 + seed * 2.3) * 0.3 + std::sin(t * 2.13 + seed * 4.1) * 0.2);
}

struct Gauge {
    double grain, grainSize, weave, softness;
};
Gauge gaugeOf(int g) {
    switch (std::clamp(g, 0, 3)) {
        case 0: return {0.55, 0.8, 0.3, 0.5};  // 65mm
        case 2: return {1.7, 1.5, 1.8, 1.6};   // 16mm
        case 3: return {2.6, 2.2, 3.0, 2.4};   // Super 8
        default: return {1.0, 1.0, 1.0, 1.0};  // 35mm
    }
}

float luma(Float4 p) { return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]; }

// What is brighter than `threshold` (softly), blurred by `radius` px; an empty picture when nothing is.
Image highlights(const Image& img, float threshold, double radius) {
    Image h(img.width, img.height, Image::Uninitialized{});
    std::atomic<bool> any{false};
    parallelRows(img.height, [&](int y0, int y1) {
        bool some = false;
        const float *p = img.row(y0), *end = img.row(y1);
        for (float* o = h.row(y0); p != end; p += 4, o += 4) {
            const Float4 v = load4(p);
            const float l = v[3] > 0 ? luma(v) / v[3] : 0;
            const float k = std::clamp((l - threshold) / std::max(1e-3f, 1 - threshold), 0.0f, 1.0f);
            some |= !(k == 0);
            store4(o, v * all4(k * k));
        }
        if (some) any = true;
    });
    if (!any) return {};
    if (radius >= 0.5) gaussianBlur(h, radius);
    return h;
}

// Whether a blur of `radius` changes anything: the smallest come out as no blur at all. (Tried on one dot.)
bool blurs(double radius) {
    Image dot(3, 1);
    dot.at(1, 0)[0] = 1;
    gaussianBlur(dot, radius, true, false);
    return dot.at(1, 0)[0] != 1;
}

// A place along a line of `n` pixels, held to its ends: the pixels either side of it and how far it is between them.
struct Place {
    int before, after;
    float part;
};
inline Place placeOn(double v, int n) {
    v = std::clamp(v, 0.0, double(n - 1));
    const int i = int(v);
    return {i, std::min(i + 1, n - 1), float(v - i)};
}

// The vignette's gain over the frame's top left quarter (the middle row and column included). The other quarters
// mirror it exactly, being as far from the centre.
PixelVector<float> vignetteQuarter(int W, int H, double vignette) {
    const int w = (W + 1) / 2, h = (H + 1) / 2;
    PixelVector<float> gain(size_t(w) * size_t(h));
    const double cx = W / 2.0, cy = H / 2.0, corner = std::hypot(cx, cy);
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                const double r = std::hypot(x + 0.5 - cx, y + 0.5 - cy) / corner;
                const double v = 1 - vignette * 0.65 * std::clamp((r - 0.35) / 0.65, 0.0, 1.0) * std::clamp((r - 0.35) / 0.65, 0.0, 1.0);
                gain[size_t(y) * size_t(w) + size_t(x)] = float(v);
            }
    });
    return gain;
}

}  // namespace

FilmLookSettings filmLookSettings(const Effect& e, FrameTime t) {
    FilmLookSettings s;
    s.gauge = int(std::lround(e.p("gauge", t, 1)));
    s.halation = e.p("halation", t, 30) / 100;
    s.bloom = e.p("bloom", t, 20) / 100;
    s.grain = e.p("grain", t, 30) / 100;
    s.weave = e.p("weave", t, 20) / 100;
    s.vignette = e.p("vignette", t, 25) / 100;
    s.softness = e.p("softness", t, 10) / 100;
    s.flicker = e.p("flicker", t) / 100;
    s.aberration = e.p("aberration", t) / 100;
    s.fade = e.p("fade", t, 10) / 100;
    return s;
}

FilmLookPlan filmLookPlan(int W, int H, const FilmLookSettings& s, FrameTime t) {
    FilmLookPlan plan;
    if (W <= 0 || H <= 0) return plan;
    const Gauge g = gaugeOf(s.gauge);
    const double unit = W / 1000.0;  // a thousandth of the frame's width
    // Gate weave and aberration: the frame moved, its red and blue a little apart.
    plan.wx = wander(double(t) * 0.25, 1.7) * s.weave * g.weave * unit * 1.2;
    plan.wy = wander(double(t) * 0.21, 5.3) * s.weave * g.weave * unit * 1.6;
    plan.aberration = s.aberration * unit * 3;
    plan.moved = std::fabs(plan.wx) > 1e-3 || std::fabs(plan.wy) > 1e-3 || plan.aberration > 1e-3;
    if (s.softness > 0) {
        plan.softRadius = std::max(0.5, s.softness * g.softness * unit * 6);
        plan.softMix = float(std::min(1.0, s.softness * 1.5));
    }
    plan.halation = s.halation, plan.bloom = s.bloom;
    plan.haloRadius = unit * 16, plan.bloomRadius = unit * 60;
    plan.flicker = 1 + float(s.flicker * 0.08 * std::sin(double(mix(uint32_t(t) * 2654435761U) & 0xffff) / 65535.0 * 6.2832));
    plan.lift = float(s.fade * 0.08);
    plan.vignette = s.vignette;
    if (s.grain > 0) {
        // Grain: noise on a grid the grain's size, new each frame.
        plan.grainSize = std::max(0.6, g.grainSize * unit * 1.2);
        plan.gridW = std::max(1, int(std::ceil(W / plan.grainSize))) + 1, plan.gridH = std::max(1, int(std::ceil(H / plan.grainSize))) + 1;
        plan.noise.resize(size_t(plan.gridW) * size_t(plan.gridH) * 3);
        const uint32_t seed = mix(uint32_t(t) * 2654435761U + 977U);
        parallelRows(plan.gridH, [&](int y0, int y1) {
            float* cell = &plan.noise[size_t(y0) * size_t(plan.gridW) * 3];
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < plan.gridW; ++x, cell += 3) {
                    // Mostly shared across the colours, as film's dye clouds are.
                    const uint32_t shared = mix(seed ^ mix(uint32_t(x) * 73856093U ^ uint32_t(y) * 19349663U));
                    for (int c = 0; c < 3; ++c) {
                        const uint32_t own = mix(shared ^ uint32_t(c + 1) * 83492791U);
                        cell[c] = (float(shared & 0xffff) / 65535.0f - 0.5f) * 0.8f + (float(own & 0xffff) / 65535.0f - 0.5f) * 0.2f;
                    }
                }
        });
        plan.grain = float(s.grain * g.grain * 0.09);
    }
    return plan;
}

void filmLook(Image& img, const FilmLookSettings& s, FrameTime t) {
    const int W = img.width, H = img.height;
    if (img.empty()) return;
    const FilmLookPlan plan = filmLookPlan(W, H, s, t);
    const double wx = plan.wx, wy = plan.wy, ab = plan.aberration;
    if (plan.moved) {
        Image src(W, H, Image::Uninitialized{});
        std::swap(src, img);  // (every pixel of `img` is written below)
        const double cx = W / 2.0, cy = H / 2.0, diag = std::hypot(cx, cy);
        auto sample = [&](const Place& x, const Place& y) {
            return between4(src.at(x.before, y.before), src.at(x.after, y.before), src.at(x.before, y.after), src.at(x.after, y.after), x.part, y.part);
        };
        auto channel = [&](const Place& x, const Place& y, int c) {
            const float *upper = src.row(y.before) + c, *lower = src.row(y.after) + c;
            const float a = upper[x.before * 4] + (upper[x.after * 4] - upper[x.before * 4]) * x.part;
            const float b = lower[x.before * 4] + (lower[x.after * 4] - lower[x.before * 4]) * x.part;
            return a + (b - a) * y.part;
        };
        std::vector<Place> columns(static_cast<size_t>(W));
        for (int x = 0; x < W; ++x) columns[size_t(x)] = placeOn(x - wx, W);
        parallelRows(H, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const double sy = y - wy, ry = (y - cy) / diag;
                const Place row = placeOn(sy, H);
                float* p = img.row(y);
                for (int x = 0; x < W; ++x, p += 4) {
                    store4(p, sample(columns[size_t(x)], row));
                    if (ab != 0) {  // (under 0, as a curve between keyframes can go, the colours part the other way)
                        const double sx = x - wx, rx = (x - cx) / diag;
                        p[0] = channel(placeOn(sx + rx * ab, W), placeOn(sy + ry * ab, H), 0);
                        p[2] = channel(placeOn(sx - rx * ab, W), placeOn(sy - ry * ab, H), 2);
                    }
                }
            }
        });
    }
    // Softness: a little of the picture's sharpness gone.
    if (plan.softRadius > 0 && blurs(plan.softRadius)) {
        Image soft = img;
        gaussianBlur(soft, plan.softRadius);
        const Float4 k = all4(plan.softMix);
        parallelRows(H, [&](int y0, int y1) {
            float *p = img.row(y0), *end = img.row(y1);
            for (const float* q = soft.row(y0); p != end; p += 4, q += 4) store4(p, load4(p) + (load4(q) - load4(p)) * k);
        });
    }
    // Halation (red-orange, close round highlights) and bloom (neutral, wider).
    const bool glows = plan.halation > 0 || plan.bloom > 0;
    const Image halo = plan.halation > 0 ? highlights(img, 0.6f, plan.haloRadius) : Image();
    const Image bloom = plan.bloom > 0 ? highlights(img, 0.75f, plan.bloomRadius) : Image();
    const float red = float(plan.halation * 1.6), wide = float(plan.bloom * 0.8);
    const Float4 haloGain{red * 1.0f, red * 0.28f, red * 0.06f, 0}, bloomGain{wide, wide, wide, 0};
    // Flicker, lifted blacks and the vignette, per pixel.
    const float flick = plan.flicker, lift = plan.lift;
    const PixelVector<float> vignette = plan.vignette != 0 ? vignetteQuarter(W, H, plan.vignette) : PixelVector<float>();
    // Grain: where each column falls between the grid's.
    const int gw = plan.gridW, gh = plan.gridH;
    const float amount = plan.grain;
    std::vector<std::pair<int, float>> cells;
    for (int x = 0; amount > 0 && x < W; ++x) {
        const double gx = x / plan.grainSize;
        const int ix = std::min(gw - 2, int(gx));
        cells.emplace_back(ix, float(gx - ix));
    }
    parallelRows(H, [&](int y0, int y1) {
        // The grid's rows above and below, already drawn out to the picture's width: a few rows of pixels share them.
        PixelVector<float> above(amount > 0 ? size_t(W) * 4 : 0), below(above.size());
        int drawn = -2;
        auto drawOut = [&](int iy, PixelVector<float>& out) {
            const float* line = &plan.noise[size_t(iy) * size_t(gw) * 3];
            float* o = out.data();
            for (const auto& [ix, fx] : cells) {
                const float* n = line + size_t(ix) * 3;
                for (int c = 0; c < 3; ++c) o[c] = n[c] + (n[c + 3] - n[c]) * fx;
                o[3] = 0;
                o += 4;
            }
        };
        for (int y = y0; y < y1; ++y) {
            float fy = 0;
            if (amount > 0) {
                const double gy = y / plan.grainSize;
                const int iy = std::min(gh - 2, int(gy));
                fy = float(gy - iy);
                if (iy != drawn) {
                    if (iy == drawn + 1) std::swap(above, below);
                    else drawOut(iy, above);
                    drawOut(iy + 1, below);
                    drawn = iy;
                }
            }
            const float* shade = vignette.empty() ? nullptr : &vignette[size_t(std::min(y, H - 1 - y)) * size_t((W + 1) / 2)];
            float* p = img.row(y);
            for (int x = 0; x < W; ++x, p += 4) {
                Float4 v = load4(p);
                float a = v[3];
                if (glows) {
                    float haloAlpha = 0, bloomAlpha = 0;
                    if (!halo.empty()) {
                        const Float4 h = load4(halo.at(x, y));
                        v += haloGain * all4(luma(h));
                        haloAlpha = float(plan.halation) * h[3];
                    }
                    if (!bloom.empty()) {
                        const Float4 b = load4(bloom.at(x, y));
                        v += bloomGain * b;
                        bloomAlpha = float(plan.bloom) * b[3];
                    }
                    a = std::min(1.0f, a + std::max(haloAlpha, bloomAlpha));
                }
                if (!(a <= 0)) {
                    v = (all4(lift * a) + v * all4(1 - lift)) * all4(flick) * all4(shade ? shade[std::min(x, W - 1 - x)] : 1.0f);
                    if (amount > 0) {
                        // Strongest in the mid-tones.
                        const float l = std::clamp(luma(v) / a, 0.0f, 1.0f);
                        const float k = amount * (0.35f + 2.6f * l * (1 - l)) * a;
                        const Float4 top = load4(&above[size_t(x) * 4]), bottom = load4(&below[size_t(x) * 4]), zero = all4(0);
                        v += (top + (bottom - top) * all4(fy)) * all4(k);
                        v = zero < v ? v : zero;
                    }
                }
                store4(p, v);
                p[3] = a;
            }
        }
    });
}

}  // namespace montage
