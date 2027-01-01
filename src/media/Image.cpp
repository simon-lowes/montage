#include "Image.h"

#include "core/Expression.h"
#include "core/WideRegisters.h"
#include "media/Float4.h"
#include "media/YcbcrExact.h"

#include <QtCore/qfloat16.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cmath>
#include <tuple>
#include <type_traits>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#ifdef __linux__
#include <sys/mman.h>
#endif

namespace montage {

namespace {
// Frame buffers are tens of megabytes. glibc serves allocations that large
// with fresh mmap()s, so every frame paid for page faults and zero-filling.
// Keeping them on the heap lets freed buffers be reused.
const bool kHeapTuned = [] {
#ifdef __GLIBC__
    mallopt(M_MMAP_THRESHOLD, 256 * 1024 * 1024);
    mallopt(M_TRIM_THRESHOLD, 512 * 1024 * 1024);
#endif
    return true;
}();
}  // namespace

void adviseLargePages(void* p, size_t bytes) noexcept {
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    // Only whole large pages inside the buffer: its neighbours are not ours.
    constexpr uintptr_t kPage = uintptr_t(2) << 20;
    const uintptr_t from = (reinterpret_cast<uintptr_t>(p) + kPage - 1) & ~(kPage - 1);
    const uintptr_t to = (reinterpret_cast<uintptr_t>(p) + bytes) & ~(kPage - 1);
    if (to <= from) return;
    const int before = errno;  // (a refusal is no error of the caller's)
    madvise(reinterpret_cast<void*>(from), to - from, MADV_HUGEPAGE);
    errno = before;
#else
    (void)p;
    (void)bytes;
#endif
}

void Image::fill(float r, float g, float b, float a) {
    const float c[4] = {r * a, g * a, b * a, a};
    auto rows = [&](size_t from, size_t to) {
        for (size_t i = from; i < to; i += 4) std::copy(c, c + 4, &px[i]);
    };
    if (width <= 0 || px.size() != size_t(width) * size_t(height) * 4) return rows(0, px.size());
    parallelRows(height, [&](int y0, int y1) { rows(size_t(y0) * size_t(width) * 4, size_t(y1) * size_t(width) * 4); });
}

void Image::clear() {
    // (a small one is done before other threads would have woken)
    constexpr size_t kSmall = size_t(1) << 18;
    if (px.size() < kSmall || width <= 0) {
        std::fill(px.begin(), px.end(), 0.0f);
        return;
    }
    const size_t row = size_t(width) * 4;
    parallelRows(height, [&](int y0, int y1) { std::fill(px.begin() + ptrdiff_t(size_t(y0) * row), px.begin() + ptrdiff_t(size_t(y1) * row), 0.0f); });
}

size_t YcbcrPlanes::bytes() const {
    const size_t sample = wide ? 2 : 1;
    return std::max(heldBytes, size_t(width) * size_t(height) * sample + size_t(chromaWidth()) * size_t(chromaHeight()) * sample * 2);
}

std::vector<float> resampleRgba(const float* src, int sw, int sh, int dw, int dh) {
    // One direction: n in, m out, each output's taps and weights (normalised).
    auto weights = [](int n, int m, std::vector<int>& first, std::vector<std::vector<float>>& w) {
        first.assign(size_t(m), 0);
        w.assign(size_t(m), {});
        const float scale = float(n) / float(m), radius = std::max(1.0f, scale);
        for (int i = 0; i < m; ++i) {
            const float c = (float(i) + 0.5f) * scale - 0.5f;
            const int j0 = int(std::ceil(c - radius)), j1 = int(std::floor(c + radius));
            first[size_t(i)] = j0;
            float sum = 0;
            for (int j = j0; j <= j1; ++j) {
                const float t = std::max(0.0f, 1.0f - std::fabs(float(j) - c) / radius);
                w[size_t(i)].push_back(t);
                sum += t;
            }
            for (float& t : w[size_t(i)]) t /= sum;
        }
    };
    std::vector<int> fx, fy;
    std::vector<std::vector<float>> wx, wy;
    weights(sw, dw, fx, wx);
    weights(sh, dh, fy, wy);
    std::vector<float> across(size_t(dw) * size_t(sh) * 4), out(size_t(dw) * size_t(dh) * 4);
    parallelRows(sh, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < dw; ++x) {
                float acc[4] = {};
                for (size_t k = 0; k < wx[size_t(x)].size(); ++k) {
                    const int j = std::clamp(fx[size_t(x)] + int(k), 0, sw - 1);
                    for (int c = 0; c < 4; ++c) acc[c] += src[(size_t(y) * size_t(sw) + size_t(j)) * 4 + size_t(c)] * wx[size_t(x)][k];
                }
                std::copy(acc, acc + 4, &across[(size_t(y) * size_t(dw) + size_t(x)) * 4]);
            }
    });
    parallelRows(dh, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < dw; ++x) {
                float acc[4] = {};
                for (size_t k = 0; k < wy[size_t(y)].size(); ++k) {
                    const int j = std::clamp(fy[size_t(y)] + int(k), 0, sh - 1);
                    for (int c = 0; c < 4; ++c) acc[c] += across[(size_t(j) * size_t(dw) + size_t(x)) * 4 + size_t(c)] * wy[size_t(y)][k];
                }
                std::copy(acc, acc + 4, &out[(size_t(y) * size_t(dw) + size_t(x)) * 4]);
            }
    });
    return out;
}

namespace {

// `n` floats as whole numbers from 0 to `top`, each kept within 0..1 first and rounded as the conversions below round.
template <class T>
void unitRow(const float* s, T* d, size_t n, float top) {
    constexpr size_t kPart = 64;
    int32_t whole[kPart];
    size_t i = 0;
    for (; i + kPart <= n; i += kPart) {
        for (size_t j = 0; j < kPart; j += 4) store4(whole + j, toInt4(unit4(load4(s + i + j)) * top + 0.5f));
        for (size_t j = 0; j < kPart; ++j) d[i + j] = T(whole[j]);
    }
    for (; i < n; ++i) d[i] = T(std::clamp(s[i], 0.0f, 1.0f) * top + 0.5f);
}

// Keys' cubic (a = -0.5) at the four samples about a point `f` (0..1) past the second: the GPU's chroma weights too
// (render/shaders/gpucolor.frag).
template <class Real>
inline void cubicChromaWeights(Real f, Real w[4]) {
    w[0] = ((Real(-0.5) * f + Real(1.0)) * f - Real(0.5)) * f;
    w[1] = (Real(1.5) * f - Real(2.5)) * f * f + Real(1.0);
    w[2] = ((Real(-1.5) * f + Real(2.0)) * f + Real(0.5)) * f;
    w[3] = (Real(0.5) * f - Real(0.5)) * f * f;
}

// Each row of `p` as straight RGB (not yet clamped to 0..1), given to put(y, r, g, b), rows in parallel. In float as
// the GPU converts; in double (media/YcbcrExact.h's exact path) with the matrix's closed-form weights. Written as plain
// loops over whole rows, which the compiler does several samples at a time.
template <class Real, class Put>
void eachYcbcrRow(const YcbcrPlanes& p, const Put& put) {
    const int W = p.width, H = p.height, cw = p.chromaWidth(), ch = p.chromaHeight();
    if (W <= 0 || H <= 0) return;
    const Real top = Real((1 << p.bits) - 1), unit = Real(1 << (p.bits - 8));
    const Real yOff = p.fullRange ? Real(0) : Real(16) * unit, yRange = p.fullRange ? top : Real(219) * unit;
    const Real cOff = p.fullRange ? Real(1 << (p.bits - 1)) : Real(128) * unit, cRange = p.fullRange ? top : Real(224) * unit;
    // `n` samples of a plane's row `y`, from its first, `step` apart starting at `first`.
    auto samples = [&p](int plane, int y, int first, int step, int n, Real* out) {
        const uint8_t* row = p.data[plane] + size_t(y) * size_t(p.stride[plane]);
        if (!p.wide) {
            if (step == 1) for (int x = 0; x < n; ++x) out[x] = Real(row[x]);
            else for (int x = 0; x < n; ++x) out[x] = Real(row[size_t(x) * 2 + size_t(first)]);
            return;
        }
        const int shift = p.shift;
        for (int x = 0; x < n; ++x) {
            uint16_t v;
            std::memcpy(&v, row + (size_t(x) * size_t(step) + size_t(first)) * 2, 2);
            out[x] = Real(v >> shift);
        }
    };
    const Real sx = Real(1 << p.log2ChromaW), sy = Real(1 << p.log2ChromaH);
    Real kr = p.kr, kb = p.kb;
    if constexpr (!std::is_same_v<Real, float>) {
        double r, b;
        closedFormWeights(p.kr, p.kb, r, b);
        kr = Real(r), kb = Real(b);
    }
    const Real kg = Real(1) - kr - kb;
    // Where each luma sample of a row falls among the chroma samples: the first of the four it is interpolated from
    // (Keys' cubic, edges repeated), and their weights.
    std::vector<int> from(static_cast<size_t>(W));
    std::vector<Real> weights(size_t(W) * 4);
    for (int x = 0; x < W; ++x) {
        const Real cx = (Real(x) - Real(p.chromaX)) / sx;
        const int cx0 = int(std::floor(cx));
        cubicChromaWeights(cx - Real(cx0), &weights[size_t(x) * 4]);
        from[size_t(x)] = cx0 - 1;
    }
    // The weights repeat every `phases` samples, a chroma sample further along each time (as they do for every siting
    // but one so odd that rounding tells): each phase is then one plain loop.
    const int phases = 1 << p.log2ChromaW;
    bool regular = W >= phases;
    for (int x = phases; x < W && regular; ++x)
        regular = from[size_t(x)] == from[size_t(x - phases)] + 1 &&
                  std::equal(&weights[size_t(x) * 4], &weights[size_t(x) * 4] + 4, &weights[size_t(x - phases) * 4]);
    // The chroma rows are kept with their ends repeated as far as any sample reaches.
    const int before = std::max(0, -from.front()), after = std::max(0, from.back() + 4 - cw);
    parallelRows(H, [&](int y0, int y1) {
        const size_t wide = size_t(before) + size_t(cw) + size_t(after);
        std::vector<Real> kept[2], column(wide), chroma[2], luma(static_cast<size_t>(W)), r(static_cast<size_t>(W)), g(static_cast<size_t>(W)),
            b(static_cast<size_t>(W)), phase(size_t(W) / size_t(phases) + 1);
        for (int k = 0; k < 2; ++k) kept[k].resize(size_t(cw) * 4), chroma[k].resize(static_cast<size_t>(W));
        int keptRow[4] = {-1, -1, -1, -1};  // the chroma rows in `kept`, each in the place its number gives
        for (int y = y0; y < y1; ++y) {
            // The four chroma rows about this one, interpolated down each column first, then along the row.
            const Real cy = (Real(y) - Real(p.chromaY)) / sy;
            const int cy0 = int(std::floor(cy));
            Real wy[4];
            cubicChromaWeights(cy - Real(cy0), wy);
            size_t at[4];
            for (int j = 0; j < 4; ++j) {
                const int row = std::clamp(cy0 - 1 + j, 0, ch - 1);
                at[j] = size_t(row & 3) * size_t(cw);
                if (keptRow[row & 3] == row) continue;
                keptRow[row & 3] = row;
                for (int k = 0; k < 2; ++k)
                    samples(p.interleaved ? 1 : 1 + k, row, p.interleaved ? k : 0, p.interleaved ? 2 : 1, cw, &kept[k][at[j]]);
            }
            for (int k = 0; k < 2; ++k) {
                Real* const mid = column.data() + before;
                const Real *c0 = &kept[k][at[0]], *c1 = &kept[k][at[1]], *c2 = &kept[k][at[2]], *c3 = &kept[k][at[3]];
                for (int x = 0; x < cw; ++x) mid[x] = wy[0] * c0[x] + wy[1] * c1[x] + wy[2] * c2[x] + wy[3] * c3[x];
                std::fill(column.data(), mid, mid[0]);
                std::fill(mid + cw, column.data() + wide, mid[cw - 1]);
                Real* const out = chroma[k].data();
                if (regular) {
                    for (int f = 0; f < phases; ++f) {
                        const Real* w = &weights[size_t(f) * 4];
                        const Real w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3];
                        const Real* v = mid + from[size_t(f)];
                        const int n = (W - f + phases - 1) / phases;
                        Real* const t = phase.data();
                        for (int x = 0; x < n; ++x) t[x] = ((w0 * v[x] + w1 * v[x + 1] + w2 * v[x + 2] + w3 * v[x + 3]) - cOff) / cRange;
                        for (int x = 0; x < n; ++x) out[x * phases + f] = t[x];
                    }
                } else {
                    for (int x = 0; x < W; ++x) {
                        const Real *w = &weights[size_t(x) * 4], *v = mid + from[size_t(x)];
                        out[x] = ((w[0] * v[0] + w[1] * v[1] + w[2] * v[2] + w[3] * v[3]) - cOff) / cRange;
                    }
                }
            }
            samples(0, y, 0, 1, W, luma.data());
            const Real *Y = luma.data(), *cb = chroma[0].data(), *cr = chroma[1].data();
            Real *R = r.data(), *G = g.data(), *B = b.data();
            const Real red = Real(2) * (Real(1) - kr), blue = Real(2) * (Real(1) - kb);
            for (int x = 0; x < W; ++x) {
                const Real l = (Y[x] - yOff) / yRange;
                const Real vr = l + red * cr[x], vb = l + blue * cb[x];
                R[x] = vr, B[x] = vb, G[x] = (l - kr * vr - kb * vb) / kg;
            }
            put(y, R, G, B);
        }
    });
}

// `p`'s pixels as float RGBA, alpha 1, into `rgba` (its width by its height).
void ycbcrInto(const YcbcrPlanes& p, float* rgba) {
    const int W = p.width;
    eachYcbcrRow<float>(p, [=](int y, const float* r, const float* g, const float* b) {
        float* o = rgba + size_t(y) * size_t(W) * 4;
        int x = 0;
        for (; x + 4 <= W; x += 4, o += 16) storePixels4(o, {unit4(load4(r + x)), unit4(load4(g + x)), unit4(load4(b + x)), all4(1)});
        for (; x < W; ++x, o += 4)
            o[0] = std::clamp(r[x], 0.0f, 1.0f), o[1] = std::clamp(g[x], 0.0f, 1.0f), o[2] = std::clamp(b[x], 0.0f, 1.0f), o[3] = 1.0f;
    });
}

}  // namespace

std::vector<float> ycbcrToRgba(const YcbcrPlanes& planes, int w, int h) {
    const int W = planes.width, H = planes.height;
    std::vector<float> rgba(size_t(W) * size_t(H) * 4);
    const YcbcrPlanes* p = planesInMemory(planes);
    if (!p) {  // (a hardware frame that could not be copied back: black)
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 1.0f;
    } else {
        ycbcrInto(*p, rgba.data());
    }
    if (w <= 0) w = W;
    if (h <= 0) h = H;
    return w == W && h == H ? rgba : resampleRgba(rgba.data(), W, H, w, h);
}

void ycbcrToRgba16(const YcbcrPlanes& planes, uint16_t* dst, bool exact) {
    const YcbcrPlanes* p = planesInMemory(planes);
    if (!p) {
        for (size_t i = 0; i < size_t(planes.width) * size_t(planes.height); ++i) dst[i * 4] = dst[i * 4 + 1] = dst[i * 4 + 2] = 0, dst[i * 4 + 3] = 65535;
        return;
    }
    const int W = p->width;
    if (exact) {
        eachYcbcrRow<double>(*p, [=](int y, const double* r, const double* g, const double* b) {
            uint16_t* o = dst + size_t(y) * size_t(W) * 4;
            for (int x = 0; x < W; ++x, o += 4) o[0] = unitTo16(r[x]), o[1] = unitTo16(g[x]), o[2] = unitTo16(b[x]), o[3] = 65535;
        });
        return;
    }
    eachYcbcrRow<float>(*p, [=](int y, const float* r, const float* g, const float* b) {
        uint16_t* o = dst + size_t(y) * size_t(W) * 4;
        float some[64];
        for (int x = 0; x < W;) {
            const int n = std::min(W - x, 16);
            if (n == 16)
                for (int i = 0; i < 16; i += 4) storePixels4(some + i * 4, {load4(r + x + i), load4(g + x + i), load4(b + x + i), all4(1)});
            else
                for (int i = 0; i < n; ++i) some[i * 4] = r[x + i], some[i * 4 + 1] = g[x + i], some[i * 4 + 2] = b[x + i], some[i * 4 + 3] = 1.0f;
            unitRow(some, o, size_t(n) * 4, 65535.0f);
            x += n, o += size_t(n) * 4;
        }
    });
}

namespace {

// Whether every pixel of a row of `w` has at least the alpha `full`: nearly every row of video and of finished frames.
// Such a row's colour needs no dividing or multiplying by alpha, so it is converted in one plain loop,
// several values at a time.
template <class T>
bool opaqueRow(const T* row, int w, T full) {
    for (int x = 0; x < w; ++x)
        if (!(row[size_t(x) * 4 + 3] >= full)) return false;
    return true;
}

}  // namespace

Image toImage(const Frame16& f) {
    if (f.planes && f.px.empty()) {
        if (const YcbcrPlanes* p = f.planes->width == f.width && f.planes->height == f.height ? planesInMemory(*f.planes) : nullptr) {
            Image img(f.width, f.height, Image::Uninitialized{});
            ycbcrInto(*p, img.px.data());
            return img;
        }
        const std::vector<float> rgba = ycbcrToRgba(*f.planes, f.width, f.height);
        Image img(f.width, f.height, Image::Uninitialized{});
        parallelRows(f.height, [&](int y0, int y1) {  // (alpha 1: premultiplied as it is)
            const size_t row = size_t(f.width) * 4;
            std::copy(rgba.data() + size_t(y0) * row, rgba.data() + size_t(y1) * row, img.row(y0));
        });
        return img;
    }
    Image img(f.width, f.height, Image::Uninitialized{});
    if (f.half) {
        // Half floats as they are (values past 0..1 kept); alpha clamped to 0..1 before premultiplying.
        parallelRows(f.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* d = img.row(y);
                qFloatFromFloat16(d, reinterpret_cast<const qfloat16*>(f.px.data() + size_t(y) * size_t(f.width) * 4), qsizetype(f.width) * 4);
                for (int x = 0; x < f.width; ++x, d += 4) {
                    float a = d[3] == d[3] ? std::clamp(d[3], 0.0f, 1.0f) : 0.0f;
                    for (int c = 0; c < 3; ++c) d[c] = std::isfinite(d[c]) ? d[c] * a : 0.0f;
                    d[3] = a;
                }
            }
        });
        return img;
    }
    constexpr float k = 1.0f / 65535.0f;
    static_assert(65535 * k == 1.0f);
    parallelRows(f.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint16_t* s = f.px.data() + size_t(y) * size_t(f.width) * 4;
            float* d = img.row(y);
            if (opaqueRow(s, f.width, uint16_t(65535))) {
                for (size_t i = 0; i < size_t(f.width) * 4; ++i) d[i] = s[i] * k;  // (times an alpha of exactly 1)
                continue;
            }
            for (int x = 0; x < f.width; ++x, s += 4, d += 4) {
                float a = s[3] * k;
                d[0] = s[0] * k * a;
                d[1] = s[1] * k * a;
                d[2] = s[2] * k * a;
                d[3] = a;
            }
        }
    });
    return img;
}

std::shared_ptr<Frame16> halfFrame(const float* rgba, int srcW, int srcH, int w, int h, double pts) {
    auto out = std::make_shared<Frame16>();
    if (w <= 0) w = srcW;
    if (h <= 0) h = srcH;
    out->width = w, out->height = h, out->pts = pts, out->half = true;
    out->px.resize(size_t(w) * size_t(h) * 4);
    if (srcW <= 0 || srcH <= 0) return out;
    // Each output pixel from the source: the average of the source pixels it covers when smaller (weighted by
    // coverage, colour weighted by alpha so edges keep their colour), bilinear when larger.
    const double sx = double(srcW) / w, sy = double(srcH) / h;
    parallelRows(h, [&](int y0, int y1) {
        std::vector<float> row(size_t(w) * 4);
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                float* d = &row[size_t(x) * 4];
                double acc[4] = {0, 0, 0, 0}, wsum = 0;
                if (sx > 1 || sy > 1) {
                    const double fx0 = x * sx, fx1 = (x + 1) * sx, fy0 = y * sy, fy1 = (y + 1) * sy;
                    for (int j = int(fy0); j < std::min(srcH, int(std::ceil(fy1))); ++j) {
                        const double wy = std::min(fy1, j + 1.0) - std::max(fy0, double(j));
                        for (int i = int(fx0); i < std::min(srcW, int(std::ceil(fx1))); ++i) {
                            const double wt = wy * (std::min(fx1, i + 1.0) - std::max(fx0, double(i)));
                            const float* p = rgba + (size_t(j) * size_t(srcW) + size_t(i)) * 4;
                            const double a = std::isfinite(p[3]) ? std::clamp(double(p[3]), 0.0, 1.0) : 0.0;
                            for (int c = 0; c < 3; ++c) acc[c] += std::isfinite(p[c]) ? wt * a * p[c] : 0.0;
                            acc[3] += wt * a;
                            wsum += wt;
                        }
                    }
                } else {
                    const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, srcW - 1.0), fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, srcH - 1.0);
                    const int x0 = int(fx), y0i = int(fy), x1 = std::min(srcW - 1, x0 + 1), y1i = std::min(srcH - 1, y0i + 1);
                    const double tx = fx - x0, ty = fy - y0i;
                    for (const auto& [i, j, wt] : {std::tuple{x0, y0i, (1 - tx) * (1 - ty)}, std::tuple{x1, y0i, tx * (1 - ty)},
                                                   std::tuple{x0, y1i, (1 - tx) * ty}, std::tuple{x1, y1i, tx * ty}}) {
                        const float* p = rgba + (size_t(j) * size_t(srcW) + size_t(i)) * 4;
                        const double a = std::isfinite(p[3]) ? std::clamp(double(p[3]), 0.0, 1.0) : 0.0;
                        for (int c = 0; c < 3; ++c) acc[c] += std::isfinite(p[c]) ? wt * a * p[c] : 0.0;
                        acc[3] += wt * a;
                        wsum += wt;
                    }
                }
                const double a = wsum > 0 ? acc[3] / wsum : 0;
                for (int c = 0; c < 3; ++c) d[c] = acc[3] > 0 ? float(std::clamp(acc[c] / acc[3], -65504.0, 65504.0)) : 0.0f;  // (half's range)
                d[3] = float(a);
            }
            qFloatToFloat16(reinterpret_cast<qfloat16*>(out->px.data() + size_t(y) * size_t(w) * 4), row.data(), qsizetype(w) * 4);
        }
    });
    return out;
}

void toRgba8(const Image& img, uint8_t* dst, size_t stride) {
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* s = img.row(y);
            uint8_t* d = dst + size_t(y) * stride;
            if (opaqueRow(s, img.width, 1.0f)) {  // (every program frame's)
                unitRow(s, d, size_t(img.width) * 4, 255.0f);
                continue;
            }
            for (int x = 0; x < img.width; ++x, s += 4, d += 4) {
                if (s[3] >= 1.0f) {  // opaque: nothing to unpremultiply
                    for (int c = 0; c < 3; ++c) d[c] = uint8_t(std::clamp(s[c], 0.0f, 1.0f) * 255.0f + 0.5f);
                    d[3] = 255;
                    continue;
                }
                float a = std::max(s[3], 0.0f);
                float inv = a > 1e-6f ? 1.0f / a : 0.0f;
                for (int c = 0; c < 3; ++c) d[c] = uint8_t(std::clamp(s[c] * inv, 0.0f, 1.0f) * 255.0f + 0.5f);
                d[3] = uint8_t(a * 255.0f + 0.5f);
            }
        }
    });
}

std::vector<uint8_t> toRgba8(const Image& img) {
    std::vector<uint8_t> out(size_t(img.width) * size_t(img.height) * 4);
    toRgba8(img, out.data(), size_t(img.width) * 4);
    return out;
}

void toRgba16(const Image& img, std::vector<uint16_t>& out) {
    out.resize(size_t(img.width) * size_t(img.height) * 4);
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* s = img.row(y);
            uint16_t* d = out.data() + size_t(y) * size_t(img.width) * 4;
            if (opaqueRow(s, img.width, 1.0f)) {
                unitRow(s, d, size_t(img.width) * 4, 65535.0f);
                continue;
            }
            for (int x = 0; x < img.width; ++x, s += 4, d += 4) {
                float a = std::clamp(s[3], 0.0f, 1.0f);
                float inv = a > 1e-6f ? 1.0f / a : 0.0f;
                for (int c = 0; c < 3; ++c) d[c] = uint16_t(std::clamp(s[c] * inv, 0.0f, 1.0f) * 65535.0f + 0.5f);
                d[3] = uint16_t(a * 65535.0f + 0.5f);
            }
        }
    });
}

// ---------------------------------------------------------------------------
// Worker pool

namespace {

thread_local bool tInsideWorker = false;

class Pool {
public:
    Pool() {
        unsigned n = std::max(1u, std::thread::hardware_concurrency());
        for (unsigned i = 0; i < n; ++i)
            threads_.emplace_back([this] {
                tInsideWorker = true;
                for (;;) {
                    std::function<void()> job;
                    {
                        std::unique_lock lock(m_);
                        cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
                        if (stop_ && jobs_.empty()) return;
                        job = std::move(jobs_.front());
                        jobs_.pop_front();
                    }
                    job();
                }
            });
    }
    ~Pool() {
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
    }
    size_t size() const { return threads_.size(); }
    void submit(std::function<void()> f) {
        {
            std::lock_guard lock(m_);
            jobs_.push_back(std::move(f));
        }
        cv_.notify_one();
    }

private:
    std::vector<std::thread> threads_;
    std::deque<std::function<void()>> jobs_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
};

Pool& pool() {
    static Pool p;
    return p;
}

}  // namespace

void parallelRows(int height, const std::function<void(int, int)>& fn) {
    if (height <= 0) return;
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    clearWideRegisters();
    fn(0, height);
    return;
#endif
    Pool& p = pool();
    // More bands than workers, each taken as a worker comes free: decoders, encoders and other programs hold some of
    // the cores for a while, and a picture is only as quick as its last band.
    constexpr size_t kBandsEach = 4;
    const int bands = int(std::min<size_t>(p.size() * kBandsEach, size_t(std::max(1, height / 16))));
    if (bands <= 1 || p.size() <= 1 || tInsideWorker) {
        clearWideRegisters();
        fn(0, height);
        return;
    }
    // The counter is only touched under the mutex, so the last worker has
    // released the mutex (and touches nothing else) before the waiting caller
    // can observe zero and destroy these locals.
    const int workers = std::min(bands, int(p.size()));
    int remaining = workers;
    std::atomic<int> next{0};
    std::mutex m;
    std::condition_variable cv;
    // Expressions evaluated in a band belong where the caller's do (core/Expression.h).
    const ExpressionContext where = currentExpressionContext();
    for (int w = 0; w < workers; ++w)
        p.submit([&] {
            {
                ExpressionScope scope(where.project, where.sequence, where.clip, where.cancel);
                for (int b; (b = next.fetch_add(1)) < bands;) {
                    clearWideRegisters();  // (as the thread that started this one left them, or the band before)
                    fn(int(int64_t(height) * b / bands), int(int64_t(height) * (b + 1) / bands));
                }
            }
            std::lock_guard lock(m);
            if (--remaining == 0) cv.notify_one();
        });
    std::unique_lock lock(m);
    cv.wait(lock, [&] { return remaining == 0; });
}

}  // namespace montage
