// Montage — bevels on a layer's alpha (see BevelFx.h).
#include "BevelFx.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "Deconvolve.h"
#include "media/Float4.h"

namespace montage::bevel {

namespace {

constexpr double kDeg = M_PI / 180;
constexpr float kFull = 1.0f - 1.0f / 512, kNone = 1.0f / 512;

Int4 loadInt4(const int32_t* p) {
    Int4 v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// For every pixel of a w x h grid that is not a source itself, the nearest pixel that is one (its index): the leftmost
// of several as near, and of those the uppermost. -1 where there is none nearer than `within`. The sources are the
// pixels less than full (`inside`), or those with anything in them.
PixelVector<int32_t> nearest(const PixelVector<float>& alpha, int w, int h, bool inside, double within) {
    // Down and up every column first: the row of the nearest source in it. A column without one has a row far off.
    constexpr int kNowhere = 1 << 29;
    PixelVector<int32_t> row(alpha.size());
    parallelRows(w, [&](int x0, int x1) {
        std::vector<int32_t> last(size_t(x1 - x0), -kNowhere);  // (the row of the last source met, in each column)
        for (int y = 0; y < h; ++y) {
            const float* a = alpha.data() + size_t(y) * size_t(w) + x0;
            int32_t* to = row.data() + size_t(y) * size_t(w) + x0;
            const Int4 here = {y, y, y, y};
            size_t x = 0;
            for (; x + 4 <= last.size(); x += 4) {
                const Float4 v = load4(a + x);
                const Int4 best = (inside ? v < all4(kFull) : v > all4(kNone)) ? here : loadInt4(&last[x]);
                store4(&last[x], best), store4(to + x, best);
            }
            for (; x < last.size(); ++x) to[x] = last[x] = (inside ? a[x] < kFull : a[x] > kNone) ? y : last[x];
        }
        std::fill(last.begin(), last.end(), kNowhere);
        for (int y = h - 1; y >= 0; --y) {
            int32_t* to = row.data() + size_t(y) * size_t(w) + x0;
            const Int4 here = {y, y, y, y};
            size_t x = 0;
            for (; x + 4 <= last.size(); x += 4) {
                const Int4 above = loadInt4(to + x), below = above == here ? here : loadInt4(&last[x]);
                store4(&last[x], below), store4(to + x, below - here < here - above ? below : above);
            }
            for (; x < last.size(); ++x) {
                const int above = to[x], below = last[x] = above == y ? y : last[x];
                to[x] = below - y < y - above ? below : above;
            }
        }
    });
    // Then along every row: of its columns' nearest sources, the nearest (the lower envelope of parabolas). Those too
    // far off are left out from the start, so a row far from every edge costs next to nothing.
    const double limit = std::min(within * within, 1e17);  // (below what a column without a source comes to)
    PixelVector<int32_t> at(alpha.size());
    parallelRows(h, [&](int y0, int y1) {
        const size_t n = size_t(w);
        std::vector<double> f(n), z(n);  // (each parabola's height, and where it starts to be the lowest)
        std::vector<int> v(n);           // (its column)
        for (int y = y0; y < y1; ++y) {
            const int32_t* from = row.data() + size_t(y) * n;
            int32_t* to = at.data() + size_t(y) * n;
            size_t count = 0;
            for (int q = 0; q < w; ++q) {
                const double fq = double(from[q] - y) * (from[q] - y);
                if (fq >= limit) continue;
                // (a source between two others in its row is nobody's nearest)
                if (from[q] == y && q > 0 && q < w - 1 && from[q - 1] == y && from[q + 1] == y) continue;
                double s = -1e30;
                while (count > 0) {
                    const int p = v[count - 1];
                    s = ((fq + double(q) * q) - (f[count - 1] + double(p) * p)) / (2.0 * q - 2.0 * p);
                    if (s > z[count - 1]) break;  // (always so for the first, which starts further off than any crossing)
                    --count;
                }
                f[count] = fq, z[count] = s, v[count] = q;
                ++count;
            }
            if (count == 0) {
                std::fill(to, to + n, -1);
                continue;
            }
            size_t k = 0;
            for (int q = 0; q < w; ++q) {
                while (k + 1 < count && z[k + 1] < q) ++k;
                const int p = v[k];
                to[q] = double(q - p) * (q - p) + f[k] < limit ? from[p] * w + p : -1;
            }
        }
    });
    return at;
}

// The signed distance on the frame with a ring of empty pixels round it (the frame's border is an edge), the ring
// included: (width + 2) x (height + 2) values. What lies further from the edge than `reach` may be given as 1e9 (or -1e9):
// a bevel is level there, and most of a picture is.
std::vector<float> signedDistance(const Image& img, bool wantInside, bool wantOutside,
                                  double reach = std::numeric_limits<double>::infinity()) {
    const int w = img.width, h = img.height, pw = w + 2, ph = h + 2;
    PixelVector<float> alpha(size_t(pw) * size_t(ph));
    parallelRows(ph, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* a = alpha.data() + size_t(y) * size_t(pw);
            a[0] = a[pw - 1] = 0;
            if (y == 0 || y == ph - 1) std::fill(a, a + pw, 0.0f);
            else
                for (int x = 1; x <= w; ++x) a[x] = std::clamp(img.row(y - 1)[x * 4 - 1], 0.0f, 1.0f);
        }
    });
    // (the edge runs through a pixel at most 0.5 across and 0.75 along from its centre, 0.902 together: a pixel whose
    // nearest such pixel is `reach` + 1 away is further than `reach` from the edge)
    PixelVector<int32_t> in, out;
    if (wantInside) in = nearest(alpha, pw, ph, true, reach + 1);
    if (wantOutside) out = nearest(alpha, pw, ph, false, reach + 1);
    auto al = [&](int x, int y) { return alpha[size_t(std::clamp(y, 0, ph - 1)) * size_t(pw) + size_t(std::clamp(x, 0, pw - 1))]; };
    // The edge as it runs through a pixel it touches, q: it lies in q as far across as q's alpha says, at right angles to
    // the way the alpha climbs there (into the layer; `level` where it climbs no way at all).
    struct Edge {
        int q = -1;
        bool level = false;
        double nx = 0, ny = 0, across = 0;
    };
    auto edgeAt = [&](int qx, int qy) {
        Edge e;
        e.q = qy * pw + qx;
        e.across = double(al(qx, qy)) - 0.5;
        e.nx = (al(qx + 1, qy - 1) + 2 * al(qx + 1, qy) + al(qx + 1, qy + 1)) - (al(qx - 1, qy - 1) + 2 * al(qx - 1, qy) + al(qx - 1, qy + 1));
        e.ny = (al(qx - 1, qy + 1) + 2 * al(qx, qy + 1) + al(qx + 1, qy + 1)) - (al(qx - 1, qy - 1) + 2 * al(qx, qy - 1) + al(qx + 1, qy - 1));
        const double len = std::hypot(e.nx, e.ny);
        e.level = len < 1e-9;
        e.nx /= len, e.ny /= len;
        return e;
    };
    // (pixels side by side have the same few edge pixels nearest: each band keeps the last it worked out, by their place)
    constexpr int kKept = 16;
    // How far pixel (x, y) is from the edge through (qx, qy), taken as straight for three quarters of a pixel either way
    // (beyond that, round its end: a corner).
    auto fromEdge = [&](int x, int y, int qx, int qy, std::vector<Edge>& kept) {
        Edge& e = kept[size_t(qy % kKept * kKept + qx % kKept)];
        if (e.q != qy * pw + qx) e = edgeAt(qx, qy);
        const double dx = x - qx, dy = y - qy;
        if (e.level) return std::hypot(dx, dy) + std::fabs(e.across);
        const double across = dx * e.nx + dy * e.ny + e.across, along = std::fabs(dx * e.ny - dy * e.nx) - 0.75;
        return along > 0 ? std::hypot(across, along) : std::fabs(across);
    };
    // The nearest pixel the edge touches is found on whole pixels, and the edge may pass closer through one beside it
    // (where it runs at a slant, or its pixel there is nearly empty or nearly full): the least over it and the pixels
    // round it that the edge crosses.
    auto nearEdge = [&](int x, int y, int q, std::vector<Edge>& kept) {
        const int qx = q % pw, qy = q / pw;
        double best = fromEdge(x, y, qx, qy, kept);
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = qx + dx, ny = qy + dy;
                if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= pw || ny >= ph) continue;
                const float an = alpha[size_t(ny) * size_t(pw) + size_t(nx)];
                if (an > kNone && an < kFull) best = std::min(best, fromEdge(x, y, nx, ny, kept));
            }
        return best;
    };
    std::vector<float> sd(size_t(pw) * size_t(ph));
    parallelRows(ph, [&](int y0, int y1) {
        std::vector<Edge> kept(size_t(kKept * kKept));
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < pw; ++x) {
                const size_t i = size_t(y) * size_t(pw) + size_t(x);
                const float a = alpha[i];
                float d;
                if (a >= kFull) d = !wantInside ? 1e9f : in[i] < 0 ? 1e9f : float(nearEdge(x, y, in[i], kept));
                else if (a <= kNone) d = !wantOutside ? -1e9f : out[i] < 0 ? -1e9f : -float(nearEdge(x, y, out[i], kept));
                else d = a - 0.5f;
                sd[i] = d;
            }
    });
    return sd;
}

// How much more (above 0) or less (below) light a height field's surface gets at a pixel than level ground does, each
// way as a share of the most it can: 1 facing the light squarely, -1 turned from it to the dark. The field has the
// ring round the frame: (x, y) is the frame's pixel.
struct Light {
    double lx, ly, lz;
    Light(double angleDeg, double altitudeDeg) {
        const double a = angleDeg * kDeg, el = std::clamp(altitudeDeg, 1.0, 89.0) * kDeg;
        lx = std::cos(a) * std::cos(el);
        ly = -std::sin(a) * std::cos(el);  // (the angle turns anticlockwise, as on the page; rows run down)
        lz = std::sin(el);
    }
    float shade(const std::vector<float>& z, int w, int x, int y) const {
        const size_t pw = size_t(w) + 2, i = size_t(y + 1) * pw + size_t(x + 1);
        const double gx = (z[i + 1] - z[i - 1]) * 0.5, gy = (z[i + pw] - z[i - pw]) * 0.5;
        if (gx == 0 && gy == 0) return 0.0f;
        const double lit = (-gx * lx - gy * ly + lz) / std::sqrt(gx * gx + gy * gy + 1) - lz;
        return float(lit > 0 ? std::min(1.0, lit / (1 - lz)) : std::max(-1.0, lit / lz));
    }
    // The same by how far the slope leans towards the light's side alone: 1 for a slope of one in one (or steeper)
    // facing it, -1 facing away, and nothing for a slope the light runs along.
    float lean(const std::vector<float>& z, int w, int x, int y, double ax, double ay) const {
        const size_t pw = size_t(w) + 2, i = size_t(y + 1) * pw + size_t(x + 1);
        const double gx = (z[i + 1] - z[i - 1]) * 0.5, gy = (z[i + pw] - z[i - pw]) * 0.5;
        if (gx == 0 && gy == 0) return 0.0f;
        return float(std::clamp((-gx * ax - gy * ay) / std::sqrt(gx * gx + gy * gy + 1) * M_SQRT2, -1.0, 1.0));
    }
};

// Whether the surface is level at four of the frame's pixels from (x, y): the light changes nothing there, as in most of
// a picture.
bool level4(const std::vector<float>& z, int w, int x, int y) {
    const size_t pw = size_t(w) + 2;
    const float* at = z.data() + size_t(y + 1) * pw + size_t(x + 1);
    const Int4 off = (load4(at + 1) != load4(at - 1)) | (load4(at + pw) != load4(at - pw));
    int64_t half[2];
    std::memcpy(half, &off, sizeof half);
    return (half[0] | half[1]) == 0;
}

float blendChannel(int mode, float base, float over) {
    switch (mode) {
        case 1: return 1 - (1 - base) * (1 - over);  // screen
        case 2: return base + over;                  // add
        case 3: return base * over;                  // multiply
        case 4: return base < 0.5f ? 2 * base * over : 1 - 2 * (1 - base) * (1 - over);  // overlay
        default: return over;
    }
}

}  // namespace

void bevelLight(double angleDeg, double altitudeDeg, double out[3]) {
    const Light l(angleDeg, altitudeDeg);
    out[0] = l.lx, out[1] = l.ly, out[2] = l.lz;
}

std::vector<float> edgeDistance(const Image& img) {
    if (img.empty()) return {};
    const std::vector<float> ringed = signedDistance(img, true, true);
    const size_t w = size_t(img.width), h = size_t(img.height);
    std::vector<float> sd(w * h);
    for (size_t y = 0; y < h; ++y) std::copy_n(ringed.begin() + std::ptrdiff_t((y + 1) * (w + 2) + 1), w, sd.begin() + std::ptrdiff_t(y * w));
    return sd;
}

std::vector<float> edgeBevelSurface(const Effect& e, FrameTime t, const Image& img, double pixelScale) {
    if (img.empty()) return {};
    const double thickness = std::max(0.5, e.p("thickness", t, 8) * pixelScale), height = std::max(0.0, e.p("height", t, 8) * pixelScale);
    const float strength = float(std::clamp(e.p("strength", t, 40) / 100, 0.0, 1.0));
    if (height <= 0 || strength <= 0) return {};
    // The chamfer: it climbs from the edge to `height` over `thickness`, and is level from there in.
    std::vector<float> z = signedDistance(img, true, false, thickness);
    const float slope = float(height / thickness), top = float(height);
    parallelRows(img.height + 2, [&](int y0, int y1) {
        const size_t pw = size_t(img.width) + 2;
        for (size_t i = size_t(y0) * pw; i < size_t(y1) * pw; ++i) z[i] = std::clamp(z[i] * slope, 0.0f, top);
    });
    return z;
}

void edgeBevel(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const std::vector<float> z = edgeBevelSurface(e, t, img, pixelScale);
    if (z.empty()) return;
    const float strength = float(std::clamp(e.p("strength", t, 40) / 100, 0.0, 1.0));
    const float light[3] = {float(e.p("light.r", t, 1)), float(e.p("light.g", t, 1)), float(e.p("light.b", t, 1))};
    const int w = img.width, h = img.height;
    // (the angle turns anticlockwise, as on the page; rows run down)
    const double angle = e.p("angle", t, 45) * kDeg, ax = std::cos(angle), ay = -std::sin(angle);
    const Light sun(0, 45);
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* px = img.row(y);
            for (int x = 0; x < w; ++x, px += 4) {
                if (x + 4 <= w && level4(z, w, x, y)) {
                    x += 3, px += 12;
                    continue;
                }
                if (px[3] <= 0) continue;
                const float s = sun.lean(z, w, x, y, ax, ay);
                if (s > 0) {
                    // Lit: the light's colour added, as much of it as the pixel is covered.
                    const float k = s * strength * px[3];
                    for (int c = 0; c < 3; ++c) px[c] += light[c] * k;
                } else if (s < 0) {
                    const float k = 1 - std::min(1.0f, -s * strength);
                    for (int c = 0; c < 3; ++c) px[c] *= k;
                }
            }
        }
    });
}

std::vector<float> layerBevelSurface(const Effect& e, FrameTime t, const Image& img, double pixelScale) {
    if (img.empty()) return {};
    const int style = std::clamp(int(std::lround(e.p("style", t, 0))), 0, 3);  // inner, outer, emboss, pillow
    const double size = std::max(0.5, e.p("size", t, 5) * pixelScale), depth = std::clamp(e.p("depth", t, 100) / 100, 0.01, 10.0);
    const float hiOp = float(std::clamp(e.p("highlight_opacity", t, 75) / 100, 0.0, 1.0)),
                shOp = float(std::clamp(e.p("shadow_opacity", t, 75) / 100, 0.0, 1.0));
    if (hiOp <= 0 && shOp <= 0) return {};
    const int w = img.width, h = img.height;
    const bool outside = style != 0;  // (what it draws beyond the layer's edge)
    std::vector<float> z = signedDistance(img, style != 1, outside, style < 2 ? size : size / 2);
    // The surface, in pixels of height: a climb from the edge inwards, a climb up to the edge from outside, one across
    // the edge, or a groove along it. Depth makes it steeper.
    const float sz = float(size), k = float(depth);
    parallelRows(h + 2, [&](int y0, int y1) {
        for (size_t i = size_t(y0) * size_t(w + 2); i < size_t(y1) * size_t(w + 2); ++i) {
            float& v = z[i];
            switch (style) {
                case 0: v = std::clamp(v, 0.0f, sz) * k; break;
                case 1: v = std::clamp(v + sz, 0.0f, sz) * k; break;
                case 2: v = std::clamp(v + sz * 0.5f, 0.0f, sz) * k; break;
                default: v = std::min(std::fabs(v), sz * 0.5f) * k; break;
            }
        }
    });
    const double sigma = e.p("soften", t, 0) * pixelScale;
    if (sigma >= 0.25) gaussianPlane(z, w + 2, h + 2, sigma);
    return z;
}

void layerBevel(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    const std::vector<float> z = layerBevelSurface(e, t, img, pixelScale);
    if (z.empty()) return;
    const int style = std::clamp(int(std::lround(e.p("style", t, 0))), 0, 3);
    const float hiOp = float(std::clamp(e.p("highlight_opacity", t, 75) / 100, 0.0, 1.0)),
                shOp = float(std::clamp(e.p("shadow_opacity", t, 75) / 100, 0.0, 1.0));
    const int hiMode = std::clamp(int(std::lround(e.p("highlight_mode", t, 1))), 0, 4), shMode = std::clamp(int(std::lround(e.p("shadow_mode", t, 3))), 0, 4);
    const float hi[3] = {float(e.p("highlight.r", t, 1)), float(e.p("highlight.g", t, 1)), float(e.p("highlight.b", t, 1))};
    const float sh[3] = {float(e.p("shadow.r", t, 0)), float(e.p("shadow.g", t, 0)), float(e.p("shadow.b", t, 0))};
    const int w = img.width, h = img.height;
    const bool outside = style != 0;
    const Light sun(e.p("angle", t, 120), e.p("altitude", t, 30));
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* px = img.row(y);
            for (int x = 0; x < w; ++x, px += 4) {
                if (x + 4 <= w && level4(z, w, x, y)) {
                    x += 3, px += 12;
                    continue;
                }
                const float a = std::clamp(px[3], 0.0f, 1.0f);
                if (a <= 0 && !outside) continue;
                const float s = sun.shade(z, w, x, y);
                if (s == 0) continue;
                const float amount = s > 0 ? s * hiOp : -s * shOp;
                const float* tint = s > 0 ? hi : sh;
                const int mode = s > 0 ? hiMode : shMode;
                // On the layer: its colour blended with the tint. Beyond it: the tint itself, under the layer's edge
                // (there is nothing of the layer there to blend with).
                float out[3];
                for (int c = 0; c < 3; ++c) {
                    const float base = a > 0 ? px[c] / a : 0.0f;
                    out[c] = (base + (blendChannel(mode, base, tint[c]) - base) * amount) * a;
                }
                if (outside && a < 1) {
                    const float under = amount * (1 - a);
                    for (int c = 0; c < 3; ++c) out[c] += tint[c] * under;
                    px[3] = a + under;
                }
                for (int c = 0; c < 3; ++c) px[c] = out[c];
            }
        }
    });
}

}  // namespace montage::bevel
