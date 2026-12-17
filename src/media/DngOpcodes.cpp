#include "DngOpcodes.h"
#include "Image.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>

namespace montage {

namespace {

// Whole-frame passes one opcode list may cost (see the appliers).
constexpr double kFramePassBudget = 16;

bool stopped(const std::atomic<bool>* cancel) { return cancel && cancel->load(std::memory_order_relaxed); }

// Big-endian reads from an opcode's parameters (opcode lists are always big-endian).
struct Reader {
    const uint8_t* p;
    size_t size, at = 0;
    bool ok = true;
    bool need(size_t n) {
        if (!ok || at + n > size) ok = false;
        return ok;
    }
    uint32_t u32() {
        if (!need(4)) return 0;
        const uint32_t v = uint32_t(p[at]) << 24 | uint32_t(p[at + 1]) << 16 | uint32_t(p[at + 2]) << 8 | p[at + 3];
        at += 4;
        return v;
    }
    double f64() {
        if (!need(8)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v = v << 8 | p[at + size_t(i)];
        at += 8;
        double d;
        std::memcpy(&d, &v, 8);
        return d;
    }
    float f32() {
        const uint32_t v = u32();
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    }
};

void putU32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
}

// ---- Warps ------------------------------------------------------------------------------------------------------

struct WarpParams {
    uint32_t kind = kWarpRectilinear;
    // WarpRectilinear: kr0..kr3, kt0, kt1. WarpFisheye: kr0..kr3. WarpRectilinear2: kr0..kr14, kt0, kt1, and the radii
    // its polynomial holds between (min, max).
    std::vector<std::array<double, 19>> sets;
    double cx = 0.5, cy = 0.5;
    bool reciprocal = false;  // (WarpRectilinear2: the radius divided by its polynomial, not multiplied)
};
bool readWarp(const DngOpcode& op, WarpParams& w) {
    if (op.id != kWarpRectilinear && op.id != kWarpFisheye && op.id != kWarpRectilinear2) return false;
    Reader r{op.params.data(), op.params.size()};
    const uint32_t n = r.u32();
    if (n < 1 || n > 4) return false;
    w.kind = op.id;
    const int count = op.id == kWarpRectilinear2 ? 19 : op.id == kWarpFisheye ? 4 : 6;
    for (uint32_t i = 0; i < n; ++i) {
        std::array<double, 19> k{};
        for (int j = 0; j < count; ++j) k[size_t(j)] = r.f64();
        w.sets.push_back(k);
    }
    w.cx = r.f64();
    w.cy = r.f64();
    if (op.id == kWarpRectilinear2) w.reciprocal = r.u32() != 0;
    for (const auto& k : w.sets) {
        for (double v : k)
            if (!std::isfinite(v) || std::fabs(v) > 1e6) return false;
        if (op.id == kWarpRectilinear2 && !(k[17] >= 0 && k[17] < k[18] && k[18] <= 1)) return false;  // (0 <= min < max <= 1)
    }
    return r.ok && std::isfinite(w.cx) && std::isfinite(w.cy) && std::fabs(w.cx) <= 1e3 && std::fabs(w.cy) <= 1e3;
}

bool warpSource(const WarpParams& w, int plane, double x, double y, int width, int height, double& sx, double& sy) {
    if (w.sets.empty()) return false;
    const auto& k = w.sets[w.sets.size() == 1 ? 0 : size_t(std::min(plane, int(w.sets.size()) - 1))];
    const double x1 = width - 1, y1 = height - 1;
    const double cx = w.cx * x1, cy = w.cy * y1;
    const double mx = std::max(std::fabs(cx), std::fabs(x1 - cx)), my = std::max(std::fabs(cy), std::fabs(y1 - cy));
    const double m = std::sqrt(mx * mx + my * my);
    if (m <= 0) return false;
    const double dx = (x - cx) / m, dy = (y - cy) / m;
    const double r2 = dx * dx + dy * dy;
    if (w.kind == kWarpFisheye) {
        const double r = std::sqrt(r2);
        double f = k[0];  // (the limit as r goes to 0)
        if (r > 1e-12) {
            const double t = std::atan(r), t2 = t * t;
            f = (k[0] * t + k[1] * t * t2 + k[2] * t * t2 * t2 + k[3] * t * t2 * t2 * t2) / r;
        }
        sx = cx + m * f * dx;
        sy = cy + m * f * dy;
        return true;
    }
    double f, kt0, kt1;
    if (w.kind == kWarpRectilinear2) {
        // Odd and even powers of the radius to the 14th, the radius held between the valid ones; multiplied, or divided.
        const double r = std::clamp(std::sqrt(r2), k[17], k[18]);
        f = 0;
        for (int p = 14; p >= 0; --p) f = f * r + k[size_t(p)];
        if (w.reciprocal) {
            if (std::fabs(f) < 1e-12) return false;
            f = 1 / f;
        }
        kt0 = k[15], kt1 = k[16];
    } else {
        f = k[0] + k[1] * r2 + k[2] * r2 * r2 + k[3] * r2 * r2 * r2;
        kt0 = k[4], kt1 = k[5];
    }
    const double xt = kt0 * (2 * dx * dy) + kt1 * (r2 + 2 * dx * dx);
    const double yt = kt1 * (2 * dx * dy) + kt0 * (r2 + 2 * dy * dy);
    sx = cx + m * (f * dx + xt);
    sy = cy + m * (f * dy + yt);
    return true;
}

// Keys' cubic (a = -0.5): the cubic spline the specification recommends.
inline double cubicWeight(double t) {
    t = std::fabs(t);
    if (t < 1) return (1.5 * t - 2.5) * t * t + 1;
    if (t < 2) return ((-0.5 * t + 2.5) * t - 4) * t + 2;
    return 0;
}
float sampleCubic(const float* src, int width, int height, int planes, int plane, double x, double y) {
    // (a far-off position, as a crafted warp gives, reads the edge: kept where the conversion to int is defined)
    x = std::clamp(x, -4.0, double(width) + 4), y = std::clamp(y, -4.0, double(height) + 4);
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    const double fx = x - ix, fy = y - iy;
    double sum = 0;
    for (int j = -1; j <= 2; ++j) {
        const double wy = cubicWeight(fy - j);
        const int yy = std::clamp(iy + j, 0, height - 1);
        const float* row = src + size_t(yy) * size_t(width) * size_t(planes);
        for (int i = -1; i <= 2; ++i) {
            const int xx = std::clamp(ix + i, 0, width - 1);
            sum += wy * cubicWeight(fx - i) * row[size_t(xx) * size_t(planes) + size_t(plane)];
        }
    }
    return float(sum);
}

void applyWarp(const WarpParams& w, float* pixels, int width, int height, int planes, const std::atomic<bool>* cancel) {
    const std::vector<float> src(pixels, pixels + size_t(width) * size_t(height) * size_t(planes));
    parallelRows(height, [&](int y0, int y1) {  // (rows on every core: a camera's lens warp on each CinemaDNG frame)
        for (int y = y0; y < y1 && !stopped(cancel); ++y)
            for (int x = 0; x < width; ++x)
                for (int p = 0; p < planes; ++p) {
                    double sx, sy;
                    if (!warpSource(w, p, x, y, width, height, sx, sy)) continue;
                    pixels[(size_t(y) * size_t(width) + size_t(x)) * size_t(planes) + size_t(p)] =
                        std::clamp(sampleCubic(src.data(), width, height, planes, p, sx, sy), 0.0f, 1.0f);
                }
    });
}

// ---- Vignette ---------------------------------------------------------------------------------------------------

struct Vignette {
    double k[5]{}, cx = 0.5, cy = 0.5;
};
bool readVignette(const DngOpcode& op, Vignette& v) {
    Reader r{op.params.data(), op.params.size()};
    for (double& k : v.k) k = r.f64();
    v.cx = r.f64();
    v.cy = r.f64();
    for (double k : v.k)
        if (!std::isfinite(k) || std::fabs(k) > 1e6) return false;
    return r.ok && std::isfinite(v.cx) && std::isfinite(v.cy) && std::fabs(v.cx) <= 1e3 && std::fabs(v.cy) <= 1e3;
}
double vignetteGain(const Vignette& v, double x, double y, int width, int height) {
    const double x1 = width - 1, y1 = height - 1;
    const double cx = v.cx * x1, cy = v.cy * y1;
    const double mx = std::max(std::fabs(cx), std::fabs(x1 - cx)), my = std::max(std::fabs(cy), std::fabs(y1 - cy));
    const double m = std::sqrt(mx * mx + my * my);
    if (m <= 0) return 1;
    const double r2 = ((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (m * m);
    return 1 + r2 * (v.k[0] + r2 * (v.k[1] + r2 * (v.k[2] + r2 * (v.k[3] + r2 * v.k[4]))));
}

// ---- Gain map ---------------------------------------------------------------------------------------------------

struct GainMap {
    uint32_t top = 0, left = 0, bottom = 0, right = 0, plane = 0, planes = 1, rowPitch = 1, colPitch = 1;
    uint32_t pointsV = 0, pointsH = 0, mapPlanes = 1;
    double spacingV = 0, spacingH = 0, originV = 0, originH = 0;
    std::vector<float> gains;  // pointsV x pointsH x mapPlanes
};
bool readGainMap(const DngOpcode& op, GainMap& g) {
    Reader r{op.params.data(), op.params.size()};
    g.top = r.u32(), g.left = r.u32(), g.bottom = r.u32(), g.right = r.u32();
    g.plane = r.u32(), g.planes = r.u32(), g.rowPitch = r.u32(), g.colPitch = r.u32();
    g.pointsV = r.u32(), g.pointsH = r.u32();
    g.spacingV = r.f64(), g.spacingH = r.f64(), g.originV = r.f64(), g.originH = r.f64();
    g.mapPlanes = r.u32();
    for (double d : {g.spacingV, g.spacingH, g.originV, g.originH})
        if (!std::isfinite(d) || std::fabs(d) > 1e6) return false;
    if (!r.ok || g.pointsV == 0 || g.pointsH == 0 || g.mapPlanes == 0 || g.pointsV > 65536 || g.pointsH > 65536 || g.mapPlanes > 4 ||
        g.rowPitch == 0 || g.colPitch == 0 || g.rowPitch > (1u << 20) || g.colPitch > (1u << 20) || uint64_t(g.pointsV) * g.pointsH * g.mapPlanes * 4 > op.params.size())
        return false;
    g.gains.resize(size_t(g.pointsV) * g.pointsH * g.mapPlanes);
    for (float& v : g.gains) {
        v = r.f32();
        if (!std::isfinite(v)) v = 1;
    }
    return r.ok;
}
// The map's gain for one of its planes at a pixel's centre (relative to the picture's size), bilinear inside the map and
// its edge values carried on outside.
double gainAt(const GainMap& g, int mapPlane, double row, double col, int width, int height) {
    const double v = ((row + 0.5) / height - g.originV) / (g.spacingV > 0 ? g.spacingV : 1);
    const double h = ((col + 0.5) / width - g.originH) / (g.spacingH > 0 ? g.spacingH : 1);
    const double cv = std::clamp(v, 0.0, double(g.pointsV - 1)), ch = std::clamp(h, 0.0, double(g.pointsH - 1));
    const int v0 = std::min(int(cv), int(g.pointsV) - 1), h0 = std::min(int(ch), int(g.pointsH) - 1);
    const int v1 = std::min(v0 + 1, int(g.pointsV) - 1), h1 = std::min(h0 + 1, int(g.pointsH) - 1);
    const double fv = cv - v0, fh = ch - h0;
    auto at = [&](int a, int b) { return double(g.gains[(size_t(a) * g.pointsH + size_t(b)) * g.mapPlanes + size_t(mapPlane)]); };
    return (1 - fv) * ((1 - fh) * at(v0, h0) + fh * at(v0, h1)) + fv * ((1 - fh) * at(v1, h0) + fh * at(v1, h1));
}

// ---- Bad pixels -------------------------------------------------------------------------------------------------

// Whether a mosaic pixel is green, for the opcode's Bayer phase (0: red top-left, 1: green on a red row, 2: green on
// a blue row, 3: blue).
bool greenAt(uint32_t phase, int row, int col) { return ((row + col) & 1) == ((phase == 1 || phase == 2) ? 0 : 1); }

// Each marked pixel replaced by the mean of its unmarked neighbours of its own colour (greens: the four diagonal ones
// and the four two away; reds and blues: the eight two away).
// (Each band's fixes found across the cores from the mosaic as it was, then made.)
void patchBadPixels(uint16_t* raw, int width, int height, int stride, uint32_t phase, const std::vector<uint8_t>& bad,
                    const std::atomic<bool>* cancel) {
    static const int kGreen[8][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}, {-2, 0}, {2, 0}, {0, -2}, {0, 2}};
    static const int kOther[8][2] = {{-2, -2}, {-2, 0}, {-2, 2}, {0, -2}, {0, 2}, {2, -2}, {2, 0}, {2, 2}};
    std::vector<std::vector<std::pair<size_t, uint16_t>>> rows(static_cast<size_t>(height));
    parallelRows(height, [&](int y0, int y1) {
        for (int y = y0; y < y1 && !stopped(cancel); ++y) {
            auto& fixes = rows[size_t(y)];
            for (int x = 0; x < width; ++x) {
                if (!bad[size_t(y) * size_t(width) + size_t(x)]) continue;
                const auto& offs = greenAt(phase, y, x) ? kGreen : kOther;
                double sum = 0;
                int n = 0;
                for (const auto& o : offs) {
                    const int yy = y + o[0], xx = x + o[1];
                    if (yy < 0 || xx < 0 || yy >= height || xx >= width || bad[size_t(yy) * size_t(width) + size_t(xx)]) continue;
                    sum += raw[size_t(yy) * size_t(stride) + size_t(xx)];
                    ++n;
                }
                if (n > 0) fixes.push_back({size_t(y) * size_t(stride) + size_t(x), uint16_t(std::lround(sum / n))});
            }
        }
    });
    if (stopped(cancel)) return;
    for (const auto& fixes : rows)
        for (const auto& [i, v] : fixes) raw[i] = v;
}

// How many whole-frame passes a gain map's area at its pitch comes to (at least a little: each opcode costs).
double gainMapPasses(const GainMap& g, int width, int height) {
    const double rows = (std::min<double>(g.bottom, height) - std::min<double>(g.top, height)) / std::max(1u, g.rowPitch);
    const double cols = (std::min<double>(g.right, width) - std::min<double>(g.left, width)) / std::max(1u, g.colPitch);
    return std::max(0.05, std::max(0.0, rows) * std::max(0.0, cols) * std::max(1u, g.planes) / std::max(1.0, double(width) * height));
}

// Pixels marked bad in a picture of planes (a linear DNG's, or one demosaiced): each marked value replaced by the mean
// of the unmarked values of its plane nearest it (the ring of eight around it, else the rings two and three away).
// `bad` has a mark for each value (pixel by pixel, plane by plane).
template <class T>
void patchPlanes(T* data, int width, int height, int planes, int pixelStride, size_t stride, const std::vector<uint8_t>& bad,
                 const std::atomic<bool>* cancel) {
    auto isBad = [&](int y, int x, int p) { return bad[(size_t(y) * size_t(width) + size_t(x)) * size_t(planes) + size_t(p)] != 0; };
    auto at = [&](int y, int x, int p) -> T& { return data[size_t(y) * stride + size_t(x) * size_t(pixelStride) + size_t(p)]; };
    std::vector<std::vector<std::pair<size_t, double>>> rows(static_cast<size_t>(height));
    parallelRows(height, [&](int y0, int y1) {
        for (int y = y0; y < y1 && !stopped(cancel); ++y)
            for (int x = 0; x < width; ++x)
                for (int p = 0; p < planes; ++p) {
                    if (!isBad(y, x, p)) continue;
                    for (int ring = 1; ring <= 3; ++ring) {
                        double sum = 0;
                        int n = 0;
                        for (int dy = -ring; dy <= ring; ++dy)
                            for (int dx = -ring; dx <= ring; ++dx) {
                                if (std::max(std::abs(dx), std::abs(dy)) != ring) continue;
                                const int yy = y + dy, xx = x + dx;
                                if (yy < 0 || xx < 0 || yy >= height || xx >= width || isBad(yy, xx, p)) continue;
                                sum += double(at(yy, xx, p));
                                ++n;
                            }
                        if (n == 0) continue;
                        rows[size_t(y)].push_back({size_t(y) * stride + size_t(x) * size_t(pixelStride) + size_t(p), sum / n});
                        break;
                    }
                }
    });
    if (stopped(cancel)) return;
    for (const auto& fixes : rows)
        for (const auto& [i, v] : fixes) {
            if constexpr (std::is_integral_v<T>) data[i] = T(std::clamp(std::lround(v), 0L, 65535L));
            else data[i] = T(v);
        }
}

// FixBadPixelsList's marks: each listed point and rectangle (`planes` values a pixel, all marked); false when the list
// runs past its parameters. Rectangles covering more than four pictures between them are left out (bounded work).
bool badPixelList(const DngOpcode& op, int width, int height, int planes, uint32_t& phase, std::vector<uint8_t>& bad) {
    Reader r{op.params.data(), op.params.size()};
    phase = r.u32();
    const uint32_t points = r.u32(), rects = r.u32();
    if (!r.ok || uint64_t(points) * 8 + uint64_t(rects) * 16 > op.params.size() || rects > 4096) return false;
    bad.assign(size_t(width) * size_t(height) * size_t(planes), 0);
    auto mark = [&](uint32_t y, uint32_t x) {
        for (int p = 0; p < planes; ++p) bad[(size_t(y) * size_t(width) + x) * size_t(planes) + size_t(p)] = 1;
    };
    for (uint32_t i = 0; i < points; ++i) {
        const uint32_t row = r.u32(), col = r.u32();
        if (row < uint32_t(height) && col < uint32_t(width)) mark(row, col);
    }
    uint64_t area = 0;
    for (uint32_t i = 0; i < rects; ++i) {
        const uint32_t t = r.u32(), l = r.u32(), b = std::min<uint32_t>(r.u32(), uint32_t(height)), rt = std::min<uint32_t>(r.u32(), uint32_t(width));
        if (t < b && l < rt) area += uint64_t(b - t) * (rt - l);
        if (area > 4 * uint64_t(width) * uint64_t(height)) break;
        for (uint32_t y = t; y < b; ++y)
            for (uint32_t x = l; x < rt; ++x) mark(y, x);
    }
    return r.ok;
}

// ---- Areas: MapTable, MapPolynomial, DeltaPerRow and -Column, ScalePerRow and -Column ---------------------------

// An opcode's area: a rectangle, `planes` planes from `plane`, and every rowPitch'th row and colPitch'th column from
// its top left.
struct Area {
    uint32_t top = 0, left = 0, bottom = 0, right = 0, plane = 0, planes = 1, rowPitch = 1, colPitch = 1;
    // (its rows and columns as the area gives them, whatever the picture's size; in 64 bits, where a whole 32-bit
    // span does not wrap round to none)
    uint64_t rows() const { return bottom > top ? (uint64_t(bottom) - top + rowPitch - 1) / rowPitch : 0; }
    uint64_t cols() const { return right > left ? (uint64_t(right) - left + colPitch - 1) / colPitch : 0; }
};
bool readArea(Reader& r, Area& a) {
    a.top = r.u32(), a.left = r.u32(), a.bottom = r.u32(), a.right = r.u32();
    a.plane = r.u32(), a.planes = r.u32(), a.rowPitch = r.u32(), a.colPitch = r.u32();
    return r.ok && a.planes > 0 && a.rowPitch > 0 && a.colPitch > 0 && a.rowPitch <= (1u << 20) && a.colPitch <= (1u << 20);
}
// Each value of an area (in the list's logical range as 0 to 1) taken to a new one.
struct PointOp {
    uint32_t id = 0;
    Area area;
    std::vector<uint16_t> table;  // MapTable's entries
    std::vector<double> poly;     // MapPolynomial's coefficients, the constant first
    std::vector<float> values;    // the deltas or scales, one for each row (or column) of the area
};
bool isPointOp(uint32_t id) { return id == kMapTable || id == kMapPolynomial || (id >= kDeltaPerRow && id <= kScalePerColumn); }
bool readPointOp(const DngOpcode& op, PointOp& o) {
    if (!isPointOp(op.id)) return false;
    Reader r{op.params.data(), op.params.size()};
    o.id = op.id;
    if (!readArea(r, o.area)) return false;
    const uint32_t n = r.u32();
    if (!r.ok) return false;
    if (op.id == kMapTable) {
        if (n == 0 || n > 65536 || uint64_t(n) * 2 > op.params.size()) return false;
        o.table.resize(n);
        for (uint16_t& v : o.table) {
            if (!r.need(2)) return false;
            v = uint16_t(r.p[r.at] << 8 | r.p[r.at + 1]);
            r.at += 2;
        }
    } else if (op.id == kMapPolynomial) {
        if (n > 8) return false;  // (the specification's highest degree)
        o.poly.resize(n + 1);
        for (double& c : o.poly) {
            c = r.f64();
            if (!std::isfinite(c) || std::fabs(c) > 1e9) return false;
        }
    } else {
        // (as many as the area has rows, or columns: the specification requires it)
        const bool perRow = op.id == kDeltaPerRow || op.id == kScalePerRow;
        if (n == 0 || n != (perRow ? o.area.rows() : o.area.cols()) || uint64_t(n) * 4 > op.params.size()) return false;
        o.values.resize(n);
        for (float& v : o.values) {
            v = r.f32();
            if (!std::isfinite(v)) return false;
        }
    }
    return r.ok;
}
// A value's new value, at the area's `row`'th row and `col`'th column (the specification's arithmetic, before clipping).
double pointValue(const PointOp& o, double v, uint32_t row, uint32_t col) {
    switch (o.id) {
        case kMapTable: {
            // (16-bit codes through the table; past its end, its last entry)
            const long i = std::clamp(std::lround(v * 65535), 0L, 65535L);
            return o.table[std::min(size_t(i), o.table.size() - 1)] / 65535.0;
        }
        case kMapPolynomial: {
            double out = 0;
            for (size_t p = o.poly.size(); p-- > 0;) out = out * v + o.poly[p];
            return out;
        }
        case kDeltaPerRow: return v + o.values[std::min<size_t>(row, o.values.size() - 1)];
        case kDeltaPerColumn: return v + o.values[std::min<size_t>(col, o.values.size() - 1)];
        case kScalePerRow: return v * o.values[std::min<size_t>(row, o.values.size() - 1)];
        case kScalePerColumn: return v * o.values[std::min<size_t>(col, o.values.size() - 1)];
        default: return v;
    }
}
// How many whole-frame passes an area at its pitch comes to.
double areaPasses(const Area& a, int width, int height, int planes) {
    const double rows = std::max(0.0, std::min<double>(a.bottom, height) - std::min<double>(a.top, height)) / a.rowPitch;
    const double cols = std::max(0.0, std::min<double>(a.right, width) - std::min<double>(a.left, width)) / a.colPitch;
    const double p = std::clamp<double>(double(planes) - a.plane, 0.0, double(a.planes));
    return std::max(0.05, rows * cols * p / std::max(1.0, double(width) * height * std::max(1, planes)));
}
// Each value of an area inside a picture (`width` x `height`, `planes` a pixel): f(y, x, plane, the area's row, its
// column), the rows across the cores.
template <class F>
void forArea(const Area& a, int width, int height, int planes, const std::atomic<bool>* cancel, F&& f) {
    if (a.top >= uint32_t(height) || a.left >= uint32_t(width) || a.plane >= uint32_t(planes)) return;
    const uint32_t y1 = std::min(a.bottom, uint32_t(height)), x1 = std::min(a.right, uint32_t(width));
    const int p1 = int(std::min<uint64_t>(uint64_t(a.plane) + a.planes, uint64_t(planes)));
    const int rows = y1 > a.top ? int((y1 - a.top + a.rowPitch - 1) / a.rowPitch) : 0;
    parallelRows(rows, [&](int r0, int r1) {
        for (int r = r0; r < r1 && !stopped(cancel); ++r) {
            const int y = int(a.top + uint32_t(r) * a.rowPitch);
            uint32_t c = 0;
            for (uint32_t x = a.left; x < x1; x += a.colPitch, ++c)
                for (int p = int(a.plane); p < p1; ++p) f(y, int(x), p, uint32_t(r), c);
        }
    });
}

// ---- Raw values: lists 1 and 2 ----------------------------------------------------------------------------------

// The raw values the lists work on: a Bayer mosaic (one plane) or a linear DNG's planes, with each value's black and
// the top of the logical range. After a TrimBounds the view is the part kept (oy, ox its corner in the values given).
struct RawView {
    uint16_t* raw = nullptr;
    int width = 0, height = 0, planes = 1, pixelStride = 1, stride = 0;
    double flat = 0, top = 65535;
    const double* pattern = nullptr;  // (a mosaic's black by position, repeating every pr rows and pc columns)
    int pr = 0, pc = 0;
    const double* planeBlack = nullptr;
    int oy = 0, ox = 0;
    bool bayer = true;
    size_t index(int y, int x, int p) const {
        return size_t(oy + y) * size_t(stride) + size_t(ox + x) * size_t(pixelStride) + size_t(p);
    }
    double black(int y, int x, int p) const {
        double b = flat;
        if (pattern) b += pattern[size_t((oy + y) % pr) * size_t(pc) + size_t((ox + x) % pc)];
        if (planeBlack) b += planeBlack[p];
        return b;
    }
};

int applyRawOpcodes(const DngOpcodeList& list, RawView v, const std::atomic<bool>* cancel, const std::function<void(double)>& progress,
                    DngBounds* trimmed) {
    if (!v.raw || v.width <= 0 || v.height <= 0 || v.planes <= 0) return 0;
    // An opcode's value at a position, normalised (0 at its black, 1 at the top), taken through `fn` and clipped to
    // the logical range.
    auto apply = [&](int y, int x, int p, auto&& fn) {
        uint16_t& s = v.raw[v.index(y, x, p)];
        const double b = v.black(y, x, p);
        const double span = std::max(1.0, v.top - b);
        const double n = fn((s - b) / span);
        s = uint16_t(std::clamp(std::lround(b + std::clamp(n, 0.0, 1.0) * span), 0L, 65535L));
    };
    bool didTrim = false;
    int applied = 0;
    // The work a list may ask for, in whole-frame passes: a camera's needs a few; a crafted one of hundreds of
    // full-frame opcodes would stall every frame of a sequence, so those past the budget are left out. Each opcode's
    // pixels across the cores, and a cancel heard between opcodes and between rows.
    double budget = kFramePassBudget;
    for (size_t i = 0; i < list.size(); ++i) {
        const DngOpcode& op = list[i];
        if (budget <= 0 || stopped(cancel)) break;
        switch (op.id) {
            case kGainMap: {
                GainMap g;
                if (!readGainMap(op, g) || g.plane >= uint32_t(v.planes)) break;
                budget -= gainMapPasses(g, v.width, v.height);
                const Area a{g.top, g.left, g.bottom, g.right, g.plane, g.planes, g.rowPitch, g.colPitch};
                forArea(a, v.width, v.height, v.planes, cancel, [&](int y, int x, int p, uint32_t, uint32_t) {
                    const double gain = gainAt(g, int(std::min(uint32_t(p) - g.plane, g.mapPlanes - 1)), y, x, v.width, v.height);
                    apply(y, x, p, [&](double n) { return n * gain; });
                });
                ++applied;
                break;
            }
            case kFixVignetteRadial: {
                Vignette vg;
                if (!readVignette(op, vg)) break;
                budget -= 1;
                parallelRows(v.height, [&](int y0, int y1) {
                    for (int y = y0; y < y1 && !stopped(cancel); ++y)
                        for (int x = 0; x < v.width; ++x) {
                            const double gain = vignetteGain(vg, x, y, v.width, v.height);
                            for (int p = 0; p < v.planes; ++p) apply(y, x, p, [&](double n) { return n * gain; });
                        }
                });
                ++applied;
                break;
            }
            case kFixBadPixelsConstant: {
                Reader r{op.params.data(), op.params.size()};
                const uint32_t constant = r.u32(), phase = r.u32();
                if (!r.ok) break;
                budget -= 2;
                std::vector<uint8_t> bad(size_t(v.width) * size_t(v.height) * size_t(v.planes));
                parallelRows(v.height, [&](int y0, int y1) {
                    for (int y = y0; y < y1; ++y)
                        for (int x = 0; x < v.width; ++x)
                            for (int p = 0; p < v.planes; ++p)
                                bad[(size_t(y) * size_t(v.width) + size_t(x)) * size_t(v.planes) + size_t(p)] = v.raw[v.index(y, x, p)] == constant;
                });
                if (v.bayer) patchBadPixels(v.raw + v.index(0, 0, 0), v.width, v.height, v.stride, phase & 3, bad, cancel);
                else patchPlanes(v.raw + v.index(0, 0, 0), v.width, v.height, v.planes, v.pixelStride, size_t(v.stride), bad, cancel);
                ++applied;
                break;
            }
            case kFixBadPixelsList: {
                uint32_t phase = 0;
                std::vector<uint8_t> bad;
                if (!badPixelList(op, v.width, v.height, v.planes, phase, bad)) break;
                budget -= 2;
                if (v.bayer) patchBadPixels(v.raw + v.index(0, 0, 0), v.width, v.height, v.stride, phase & 3, bad, cancel);
                else patchPlanes(v.raw + v.index(0, 0, 0), v.width, v.height, v.planes, v.pixelStride, size_t(v.stride), bad, cancel);
                ++applied;
                break;
            }
            case kTrimBounds: {
                Reader r{op.params.data(), op.params.size()};
                const uint32_t t = r.u32(), l = r.u32(), b = std::min(r.u32(), uint32_t(v.height)), rt = std::min(r.u32(), uint32_t(v.width));
                if (!r.ok || t >= b || l >= rt) break;
                v.oy += int(t), v.ox += int(l);
                v.height = int(b - t), v.width = int(rt - l);
                didTrim = true;
                ++applied;
                break;
            }
            default: {
                PointOp o;
                if (!readPointOp(op, o)) break;  // (warps belong to list 3)
                budget -= areaPasses(o.area, v.width, v.height, v.planes);
                forArea(o.area, v.width, v.height, v.planes, cancel, [&](int y, int x, int p, uint32_t row, uint32_t col) {
                    apply(y, x, p, [&](double n) { return pointValue(o, n, row, col); });
                });
                ++applied;
                break;
            }
        }
        if (progress) progress(double(i + 1) / double(list.size()));
    }
    if (trimmed && didTrim) *trimmed = DngBounds{v.oy, v.ox, v.oy + v.height, v.ox + v.width};
    return stopped(cancel) ? -1 : applied;
}

}  // namespace

bool parseDngOpcodeList(const uint8_t* data, size_t size, DngOpcodeList& out) {
    out.clear();
    Reader r{data, size};
    const uint32_t count = r.u32();
    if (!r.ok || count > 256) return false;  // (cameras write a handful; this bounds the work a crafted file asks for)
    for (uint32_t i = 0; i < count; ++i) {
        DngOpcode op;
        op.id = r.u32();
        op.version = r.u32();
        op.flags = r.u32();
        const uint32_t bytes = r.u32();
        if (!r.need(bytes)) return false;
        op.params.assign(data + r.at, data + r.at + bytes);
        r.at += bytes;
        out.push_back(std::move(op));
    }
    return r.ok;
}

std::vector<uint8_t> dngOpcodeListBytes(const DngOpcodeList& list) {
    std::vector<uint8_t> out;
    putU32(out, uint32_t(list.size()));
    for (const DngOpcode& op : list) {
        putU32(out, op.id);
        putU32(out, op.version);
        putU32(out, op.flags);
        putU32(out, uint32_t(op.params.size()));
        out.insert(out.end(), op.params.begin(), op.params.end());
    }
    return out;
}

bool readDngOpcodeLists(const std::string& path, DngOpcodeLists& out) {
    out = {};
    std::unique_ptr<FILE, int (*)(FILE*)> f(std::fopen(path.c_str(), "rb"), std::fclose);
    if (!f) return false;
    std::fseek(f.get(), 0, SEEK_END);
    const long fileSize = std::ftell(f.get());
    uint8_t head[8];
    std::fseek(f.get(), 0, SEEK_SET);
    if (fileSize < 8 || std::fread(head, 1, 8, f.get()) != 8) return false;
    const bool le = head[0] == 'I' && head[1] == 'I';
    if (!le && !(head[0] == 'M' && head[1] == 'M')) return false;
    auto u16 = [&](const uint8_t* p) { return uint16_t(le ? p[0] | p[1] << 8 : p[0] << 8 | p[1]); };
    auto u32 = [&](const uint8_t* p) {
        return le ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                  : uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
    };
    if (u16(head + 2) != 42) return false;
    auto readAt = [&](uint32_t at, size_t n, std::vector<uint8_t>& buf) {
        if (uint64_t(at) + n > uint64_t(fileSize)) return false;
        buf.resize(n);
        std::fseek(f.get(), long(at), SEEK_SET);
        return std::fread(buf.data(), 1, n, f.get()) == n;
    };
    // IFD 0 and its chain, and their SubIFDs (one level down, as DNGs put the raw picture there behind a preview).
    std::vector<uint32_t> todo{u32(head + 4)};
    std::vector<uint32_t> seen;
    bool found = false;
    while (!todo.empty() && seen.size() < 64 && !found) {
        const uint32_t ifd = todo.front();
        todo.erase(todo.begin());
        if (ifd == 0 || std::find(seen.begin(), seen.end(), ifd) != seen.end()) continue;
        seen.push_back(ifd);
        std::vector<uint8_t> buf;
        if (!readAt(ifd, 2, buf)) continue;
        const uint16_t n = u16(buf.data());
        std::vector<uint8_t> entries;
        if (!readAt(ifd + 2, size_t(n) * 12 + 4, entries)) continue;
        uint32_t subfileType = 0;
        std::pair<uint32_t, uint32_t> lists[3] = {};  // (offset, size)
        for (int i = 0; i < n; ++i) {
            const uint8_t* e = &entries[size_t(i) * 12];
            const uint16_t tag = u16(e), type = u16(e + 2);
            const uint32_t count = u32(e + 4);
            if (tag == 254) subfileType = type == 3 ? u16(e + 8) : u32(e + 8);
            else if (tag == 330 && (type == 4 || type == 13)) {
                if (count == 1) todo.push_back(u32(e + 8));
                else if (std::vector<uint8_t> subs; count <= 64 && readAt(u32(e + 8), size_t(count) * 4, subs))
                    for (uint32_t k = 0; k < count; ++k) todo.push_back(u32(&subs[size_t(k) * 4]));
            } else if (tag == 51008 || tag == 51009 || tag == 51022) {
                const int which = tag == 51008 ? 0 : tag == 51009 ? 1 : 2;
                lists[which] = {count <= 4 ? ifd + 2 + uint32_t(i) * 12 + 8 : u32(e + 8), count};  // (UNDEFINED: a byte each)
            }
        }
        todo.push_back(u32(&entries[size_t(n) * 12]));  // (the next IFD)
        if (subfileType != 0) continue;
        found = true;
        for (int k = 0; k < 3; ++k) {
            if (lists[k].second == 0 || lists[k].second > (64u << 20)) continue;
            std::vector<uint8_t> bytes;
            if (readAt(lists[k].first, lists[k].second, bytes)) parseDngOpcodeList(bytes.data(), bytes.size(), out.list[k]);
        }
    }
    return found;
}

bool dngWarpSource(const DngOpcode& op, int plane, double x, double y, int width, int height, double& sx, double& sy) {
    WarpParams w;
    return readWarp(op, w) && warpSource(w, plane, x, y, width, height, sx, sy);
}

int applyDngMosaicOpcodes(const DngOpcodeList& list, int stage, uint16_t* raw, int width, int height, int stride, double black,
                          double white, const double* blackPattern, int patternRows, int patternCols, const std::atomic<bool>* cancel,
                          const std::function<void(double)>& progress, DngBounds* trimmed) {
    RawView v;
    v.raw = raw, v.width = width, v.height = height, v.stride = stride;
    v.top = stage == 1 ? 65535.0 : white;  // (the logical range: list 1's the stored values', list 2's 0..1)
    v.flat = stage == 1 ? 0.0 : black;
    if (stage != 1 && blackPattern && patternRows > 0 && patternCols > 0) v.pattern = blackPattern, v.pr = patternRows, v.pc = patternCols;
    return applyRawOpcodes(list, v, cancel, progress, trimmed);
}

int applyDngLinearOpcodes(const DngOpcodeList& list, int stage, uint16_t* raw, int width, int height, int planes, int pixelStride, int stride,
                          const double* black, double white, const std::atomic<bool>* cancel, const std::function<void(double)>& progress,
                          DngBounds* trimmed) {
    if (planes < 1 || planes > 4 || pixelStride < planes) return 0;
    RawView v;
    v.raw = raw, v.width = width, v.height = height, v.planes = planes, v.pixelStride = pixelStride, v.stride = stride;
    v.top = stage == 1 ? 65535.0 : white;
    v.planeBlack = stage == 1 ? nullptr : black;
    v.bayer = false;
    return applyRawOpcodes(list, v, cancel, progress, trimmed);
}

bool dngListTrims(const DngOpcodeList& list) {
    return std::any_of(list.begin(), list.end(), [](const DngOpcode& op) { return op.id == kTrimBounds; });
}

int applyDngPictureOpcodes(const DngOpcodeList& list, float* pixels, int width, int height, int planes, int fullWidth, int fullHeight,
                           const std::atomic<bool>* cancel, const std::function<void(double)>& progress, DngBounds* trimmed) {
    if (!pixels || width <= 0 || height <= 0 || planes <= 0) return 0;
    // An area's place and pitch are in the full picture's pixels; a smaller one (half size) takes them scaled.
    double scaleY = fullHeight > 0 ? double(height) / fullHeight : 1.0, scaleX = fullWidth > 0 ? double(width) / fullWidth : 1.0;
    auto scaled = [](uint32_t v, double s, int limit) { return int(std::min<double>(std::ceil(v * s - 1e-9), limit)); };
    auto value = [&](int y, int x, int p) -> float& { return pixels[(size_t(y) * size_t(width) + size_t(x)) * size_t(planes) + size_t(p)]; };
    int keptTop = 0, keptLeft = 0;  // (what a TrimBounds kept, in the picture as given)
    bool didTrim = false;
    int applied = 0, warps = 0;
    bool skipWarp = false;
    double budget = kFramePassBudget;  // (as for the mosaic's lists)
    for (size_t i = 0; i < list.size(); ++i) {
        const DngOpcode& op = list[i];
        if (budget <= 0 || stopped(cancel)) break;
        const bool skip = skipWarp;
        skipWarp = false;
        switch (op.id) {
            case kWarpRectilinear:
            case kWarpFisheye:
            case kWarpRectilinear2: {
                WarpParams w;
                if ((skip && op.id != kWarpRectilinear2) || ++warps > 4 || !readWarp(op, w)) break;  // (a camera writes one or two)
                budget -= 4;  // (a cubic resample of every plane: dearer than a gain)
                applyWarp(w, pixels, width, height, planes, cancel);
                // The skip rule: a WarpRectilinear or WarpFisheye straight after an optional WarpRectilinear2 is its
                // stand-in for older readers.
                skipWarp = op.id == kWarpRectilinear2 && (op.flags & 1);
                ++applied;
                break;
            }
            case kFixVignetteRadial: {
                Vignette vg;
                if (!readVignette(op, vg)) break;
                budget -= 1;
                parallelRows(height, [&](int y0, int y1) {
                    for (int y = y0; y < y1 && !stopped(cancel); ++y)
                        for (int x = 0; x < width; ++x) {
                            const float g = float(vignetteGain(vg, x, y, width, height));
                            float* px = pixels + (size_t(y) * size_t(width) + size_t(x)) * size_t(planes);
                            for (int p = 0; p < planes; ++p) px[p] = std::clamp(px[p] * g, 0.0f, 1.0f);
                        }
                });
                ++applied;
                break;
            }
            case kGainMap: {
                GainMap g;
                if (!readGainMap(op, g)) break;
                budget -= gainMapPasses(g, int(std::lround(width / scaleX)), int(std::lround(height / scaleY)));
                const int y0 = scaled(g.top, scaleY, height), y1 = scaled(g.bottom, scaleY, height);
                const int x0 = scaled(g.left, scaleX, width), x1 = scaled(g.right, scaleX, width);
                const int rowStep = std::max(1, int(std::lround(g.rowPitch * scaleY))), colStep = std::max(1, int(std::lround(g.colPitch * scaleX)));
                const int rows = y1 > y0 ? (y1 - y0 + rowStep - 1) / rowStep : 0;
                parallelRows(rows, [&](int r0, int r1) {
                    for (int r = r0; r < r1 && !stopped(cancel); ++r) {
                        const int y = y0 + r * rowStep;
                        for (int x = x0; x < x1; x += colStep)
                            for (uint32_t k = 0; k < g.planes; ++k) {
                                const uint32_t p = g.plane + k;
                                if (p >= uint32_t(planes)) break;
                                const int mp = int(std::min(k, g.mapPlanes - 1));
                                float& v = value(y, x, int(p));
                                v = std::clamp(float(v * gainAt(g, mp, y, x, width, height)), 0.0f, 1.0f);
                            }
                    }
                });
                ++applied;
                break;
            }
            case kFixBadPixelsConstant:
            case kFixBadPixelsList: {
                // (on a demosaiced picture: from the nearest good pixels of each plane)
                std::vector<uint8_t> bad;
                uint32_t phase = 0;
                if (op.id == kFixBadPixelsList) {
                    if (!badPixelList(op, width, height, planes, phase, bad)) break;
                } else {
                    Reader r{op.params.data(), op.params.size()};
                    const uint32_t constant = r.u32();
                    if (!r.ok) break;
                    bad.assign(size_t(width) * size_t(height) * size_t(planes), 0);
                    const float c = float(constant / 65535.0);
                    for (size_t k = 0; k < bad.size(); ++k) bad[k] = std::fabs(pixels[k] - c) < 0.5f / 65535;
                }
                budget -= 2;
                patchPlanes(pixels, width, height, planes, planes, size_t(width) * size_t(planes), bad, cancel);
                ++applied;
                break;
            }
            case kTrimBounds: {
                Reader r{op.params.data(), op.params.size()};
                const uint32_t ft = r.u32(), fl = r.u32(), fb = r.u32(), fr = r.u32();
                const int t = scaled(ft, scaleY, height), l = scaled(fl, scaleX, width), b = scaled(fb, scaleY, height), rt = scaled(fr, scaleX, width);
                if (!r.ok || t >= b || l >= rt) break;
                // The rows kept moved up to the start, each cut to the columns kept.
                const int nw = rt - l, nh = b - t;
                for (int y = 0; y < nh; ++y)
                    std::memmove(pixels + size_t(y) * size_t(nw) * size_t(planes), &value(t + y, l, 0), size_t(nw) * size_t(planes) * sizeof(float));
                keptTop += t, keptLeft += l;
                // (the full picture's size kept in step, for the areas of opcodes after it)
                if (fullWidth > 0) fullWidth = int(std::min<uint32_t>(fr, uint32_t(fullWidth)) - std::min<uint32_t>(fl, uint32_t(fullWidth)));
                if (fullHeight > 0) fullHeight = int(std::min<uint32_t>(fb, uint32_t(fullHeight)) - std::min<uint32_t>(ft, uint32_t(fullHeight)));
                width = nw, height = nh;
                scaleY = fullHeight > 0 ? double(height) / fullHeight : 1.0, scaleX = fullWidth > 0 ? double(width) / fullWidth : 1.0;
                didTrim = true;
                ++applied;
                break;
            }
            default: {
                PointOp o;
                if (!readPointOp(op, o)) break;
                budget -= areaPasses(o.area, int(std::lround(width / scaleX)), int(std::lround(height / scaleY)), planes);
                if (scaleX == 1 && scaleY == 1) {
                    forArea(o.area, width, height, planes, cancel, [&](int y, int x, int p, uint32_t row, uint32_t col) {
                        float& v = value(y, x, p);
                        v = float(std::clamp(pointValue(o, v, row, col), 0.0, 1.0));
                    });
                } else {
                    // A smaller picture: its pixels in the area (scaled), each taking the row and column of the full
                    // picture nearest its centre.
                    const Area& a = o.area;
                    const int y0 = scaled(a.top, scaleY, height), y1 = scaled(a.bottom, scaleY, height);
                    const int x0 = scaled(a.left, scaleX, width), x1 = scaled(a.right, scaleX, width);
                    const int p1 = int(std::min<uint64_t>(uint64_t(a.plane) + a.planes, uint64_t(planes)));
                    parallelRows(std::max(0, y1 - y0), [&](int r0, int r1) {
                        for (int y = y0 + r0; y < y0 + r1 && !stopped(cancel); ++y) {
                            const double fy = (y + 0.5) / scaleY - 0.5 - a.top;
                            const uint32_t row = uint32_t(std::clamp(std::lround(fy / a.rowPitch), 0L, long(std::min<uint64_t>(std::max<uint64_t>(1, a.rows()), uint64_t(1) << 31)) - 1));
                            for (int x = x0; x < x1; ++x) {
                                const double fx = (x + 0.5) / scaleX - 0.5 - a.left;
                                const uint32_t col = uint32_t(std::clamp(std::lround(fx / a.colPitch), 0L, long(std::min<uint64_t>(std::max<uint64_t>(1, a.cols()), uint64_t(1) << 31)) - 1));
                                for (int p = int(a.plane); p < p1; ++p) {
                                    float& v = value(y, x, p);
                                    v = float(std::clamp(pointValue(o, v, row, col), 0.0, 1.0));
                                }
                            }
                        }
                    });
                }
                ++applied;
                break;
            }
        }
        if (progress) progress(double(i + 1) / double(list.size()));
    }
    if (trimmed && didTrim) *trimmed = DngBounds{keptTop, keptLeft, keptTop + height, keptLeft + width};
    return stopped(cancel) ? -1 : applied;
}

}  // namespace montage
