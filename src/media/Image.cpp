#include "Image.h"

#include "core/Expression.h"
#include "media/YcbcrExact.h"

#include <QtCore/qfloat16.h>

#include <algorithm>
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

void Image::fill(float r, float g, float b, float a) {
    for (size_t i = 0; i < px.size(); i += 4) {
        px[i] = r * a;
        px[i + 1] = g * a;
        px[i + 2] = b * a;
        px[i + 3] = a;
    }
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

// Keys' cubic (a = -0.5) at the four samples about a point `f` (0..1) past the second: the GPU's chroma weights too
// (render/shaders/gpucolor.frag).
template <class Real>
inline void cubicChromaWeights(Real f, Real w[4]) {
    w[0] = ((Real(-0.5) * f + Real(1.0)) * f - Real(0.5)) * f;
    w[1] = (Real(1.5) * f - Real(2.5)) * f * f + Real(1.0);
    w[2] = ((Real(-1.5) * f + Real(2.0)) * f + Real(0.5)) * f;
    w[3] = (Real(0.5) * f - Real(0.5)) * f * f;
}

// Each pixel of `p` as straight RGB clamped to 0..1, given to put(x, y, r, g, b) row band by row band in parallel.
// In float as the GPU converts; in double (media/YcbcrExact.h's exact path) with the matrix's closed-form weights.
template <class Real, class Put>
void eachYcbcrPixel(const YcbcrPlanes& p, const Put& put) {
    const int W = p.width, H = p.height, cw = p.chromaWidth(), ch = p.chromaHeight();
    const Real top = Real((1 << p.bits) - 1), unit = Real(1 << (p.bits - 8));
    const Real yOff = p.fullRange ? Real(0) : Real(16) * unit, yRange = p.fullRange ? top : Real(219) * unit;
    const Real cOff = p.fullRange ? Real(1 << (p.bits - 1)) : Real(128) * unit, cRange = p.fullRange ? top : Real(224) * unit;
    auto sample = [&](int plane, int x, int y) {
        const uint8_t* row = p.data[plane] + size_t(y) * size_t(p.stride[plane]);
        if (!p.wide) return Real(row[x]);
        uint16_t v;
        std::memcpy(&v, row + size_t(x) * 2, 2);
        return Real(v >> p.shift);
    };
    auto chroma = [&](int which, int x, int y) {  // (Cb 0, Cr 1)
        return p.interleaved ? sample(1, x * 2 + which, y) : sample(1 + which, x, y);
    };
    const Real sx = Real(1 << p.log2ChromaW), sy = Real(1 << p.log2ChromaH);
    Real kr = p.kr, kb = p.kb;
    if constexpr (!std::is_same_v<Real, float>) {
        double r, b;
        closedFormWeights(p.kr, p.kb, r, b);
        kr = Real(r), kb = Real(b);
    }
    const Real kg = Real(1) - kr - kb;
    parallelRows(H, [&](int y0, int y1) {
        std::vector<Real> column(size_t(cw) * 2);  // each chroma column's Cb and Cr at this row, interpolated down
        for (int y = y0; y < y1; ++y) {
            // Where the luma sample falls among the chroma samples, interpolated from the four either side (Keys'
            // cubic, edges repeated): down each column first, then along the row.
            const Real cy = (Real(y) - Real(p.chromaY)) / sy;
            const int cy0 = int(std::floor(cy));
            Real wy[4];
            cubicChromaWeights(cy - Real(cy0), wy);
            int ys[4];
            for (int j = 0; j < 4; ++j) ys[j] = std::clamp(cy0 - 1 + j, 0, ch - 1);
            for (int x = 0; x < cw; ++x)
                for (int k = 0; k < 2; ++k) {
                    Real v = 0;
                    for (int j = 0; j < 4; ++j) v += wy[j] * chroma(k, x, ys[j]);
                    column[size_t(x) * 2 + size_t(k)] = v;
                }
            for (int x = 0; x < W; ++x) {
                const Real cx = (Real(x) - Real(p.chromaX)) / sx;
                const int cx0 = int(std::floor(cx));
                Real wx[4];
                cubicChromaWeights(cx - Real(cx0), wx);
                Real c[2] = {0, 0};
                for (int i = 0; i < 4; ++i) {
                    const Real* v = &column[size_t(std::clamp(cx0 - 1 + i, 0, cw - 1)) * 2];
                    c[0] += wx[i] * v[0], c[1] += wx[i] * v[1];
                }
                for (Real& v : c) v = (v - cOff) / cRange;
                const Real Y = (sample(0, x, y) - yOff) / yRange;
                const Real r = Y + Real(2) * (Real(1) - kr) * c[1], b = Y + Real(2) * (Real(1) - kb) * c[0];
                const Real g = (Y - kr * r - kb * b) / kg;
                put(x, y, std::clamp(r, Real(0), Real(1)), std::clamp(g, Real(0), Real(1)), std::clamp(b, Real(0), Real(1)));
            }
        }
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
        eachYcbcrPixel<float>(*p, [&](int x, int y, float r, float g, float b) {
            float* o = &rgba[(size_t(y) * size_t(W) + size_t(x)) * 4];
            o[0] = r, o[1] = g, o[2] = b, o[3] = 1.0f;
        });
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
    if (exact) {
        eachYcbcrPixel<double>(*p, [&](int x, int y, double r, double g, double b) {
            uint16_t* o = dst + (size_t(y) * size_t(p->width) + size_t(x)) * 4;
            o[0] = unitTo16(r), o[1] = unitTo16(g), o[2] = unitTo16(b), o[3] = 65535;
        });
        return;
    }
    eachYcbcrPixel<float>(*p, [&](int x, int y, float r, float g, float b) {
        uint16_t* o = dst + (size_t(y) * size_t(p->width) + size_t(x)) * 4;
        o[0] = uint16_t(r * 65535.0f + 0.5f), o[1] = uint16_t(g * 65535.0f + 0.5f), o[2] = uint16_t(b * 65535.0f + 0.5f);
        o[3] = 65535;
    });
}

Image toImage(const Frame16& f) {
    if (f.planes && f.px.empty()) {
        const std::vector<float> rgba = ycbcrToRgba(*f.planes, f.width, f.height);
        Image img(f.width, f.height, Image::Uninitialized{});
        std::copy(rgba.begin(), rgba.end(), img.px.begin());  // (alpha 1: premultiplied as it is)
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
    const float k = 1.0f / 65535.0f;
    parallelRows(f.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint16_t* s = f.px.data() + size_t(y) * size_t(f.width) * 4;
            float* d = img.row(y);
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
            for (int x = 0; x < img.width; ++x, s += 4, d += 4) {
                if (s[3] >= 1.0f) {  // opaque (every program frame): nothing to unpremultiply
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
    Pool& p = pool();
    int bands = int(std::min<size_t>(p.size(), size_t(std::max(1, height / 16))));
    if (bands <= 1 || tInsideWorker) {
        fn(0, height);
        return;
    }
    // The counter is only touched under the mutex, so the last worker has
    // released the mutex (and touches nothing else) before the waiting caller
    // can observe zero and destroy these locals.
    int remaining = bands;
    std::mutex m;
    std::condition_variable cv;
    // Expressions evaluated in a band belong where the caller's do (core/Expression.h).
    const ExpressionContext where = currentExpressionContext();
    for (int b = 0; b < bands; ++b) {
        int y0 = int(int64_t(height) * b / bands);
        int y1 = int(int64_t(height) * (b + 1) / bands);
        p.submit([&, y0, y1] {
            {
                ExpressionScope scope(where.project, where.sequence, where.clip, where.cancel);
                fn(y0, y1);
            }
            std::lock_guard lock(m);
            if (--remaining == 0) cv.notify_one();
        });
    }
    std::unique_lock lock(m);
    cv.wait(lock, [&] { return remaining == 0; });
}

}  // namespace montage
