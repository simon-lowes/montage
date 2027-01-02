#include "Resample.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace montage::web {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kHalfTaps = 32;
constexpr double kBeta = 7.0;
constexpr int kTableSteps = 16384;

// Modified Bessel function of the first kind, I0(x), via power series.
double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double half = x * 0.5;
    for (int k = 1; k < 25; ++k) {
        term *= (half / k) * (half / k);
        sum += term;
        if (term < sum * 1e-15) break;
    }
    return sum;
}

double sinc(double x) {
    if (std::fabs(x) < 1e-12) return 1.0;
    const double px = kPi * x;
    return std::sin(px) / px;
}

// Because cutoff = min(1, ratio) and support = kHalfTaps / cutoff,
// |d| * cutoff == (|d| / support) * kHalfTaps == u * kHalfTaps for u in [0, 1].
// So sinc(d * cutoff) * kaiser(u) depends only on u and is identical for all ratios.
const std::array<float, kTableSteps + 2>& kaiserSincTable() {
    static const std::array<float, kTableSteps + 2> table = [] {
        std::array<float, kTableSteps + 2> t{};
        const double invI0 = 1.0 / besselI0(kBeta);
        for (int idx = 0; idx <= kTableSteps; ++idx) {
            const double u = double(idx) / double(kTableSteps);
            const double window = besselI0(kBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) * invI0;
            t[size_t(idx)] = float(sinc(u * double(kHalfTaps)) * window);
        }
        t[size_t(kTableSteps + 1)] = 0.0f;
        return t;
    }();
    return table;
}

inline double lookupKernel(const float* tbl, double pos) {
    const int idx = int(pos);
    const double frac = pos - double(idx);
    const double a = double(tbl[idx]);
    return a + (double(tbl[idx + 1]) - a) * frac;
}

}  // namespace

std::vector<float> resample(const std::vector<float>& interleaved, int channels, int from, int to) {
    if (channels <= 0 || from <= 0 || to <= 0 || interleaved.empty()) return {};
    if (from == to) return interleaved;
    const int64_t inFrames = int64_t(interleaved.size() / size_t(channels));
    if (inFrames == 0) return {};
    const int64_t outFrames = std::max<int64_t>(1, int64_t(std::llround(double(inFrames) * double(to) / double(from))));
    const double ratio = double(to) / double(from);
    const double invRatio = 1.0 / ratio;
    const double cutoff = std::min(1.0, ratio);
    const double support = double(kHalfTaps) / cutoff;
    const double posScale = double(kTableSteps) / support;
    const float* tbl = kaiserSincTable().data();
    const float* in = interleaved.data();

    std::vector<float> out(size_t(outFrames) * size_t(channels), 0.0f);
    float* dst = out.data();

    if (channels == 2) {
        for (int64_t o = 0; o < outFrames; ++o) {
            const double center = double(o) * invRatio;
            const int64_t lo = std::max<int64_t>(0, int64_t(std::ceil(center - support)));
            const int64_t hi = std::min<int64_t>(inFrames - 1, int64_t(std::floor(center + support)));
            double acc0 = 0.0;
            double acc1 = 0.0;
            double wSum = 0.0;
            for (int64_t i = lo; i <= hi; ++i) {
                const double pos = std::fabs(double(i) - center) * posScale;
                if (pos >= double(kTableSteps)) continue;
                const double w = lookupKernel(tbl, pos);
                wSum += w;
                const size_t base = size_t(i) * 2;
                acc0 += w * double(in[base]);
                acc1 += w * double(in[base + 1]);
            }
            const double norm = wSum != 0.0 ? 1.0 / wSum : 0.0;
            const size_t obase = size_t(o) * 2;
            dst[obase] = float(acc0 * norm);
            dst[obase + 1] = float(acc1 * norm);
        }
        return out;
    }

    if (channels == 1) {
        for (int64_t o = 0; o < outFrames; ++o) {
            const double center = double(o) * invRatio;
            const int64_t lo = std::max<int64_t>(0, int64_t(std::ceil(center - support)));
            const int64_t hi = std::min<int64_t>(inFrames - 1, int64_t(std::floor(center + support)));
            double acc0 = 0.0;
            double wSum = 0.0;
            for (int64_t i = lo; i <= hi; ++i) {
                const double pos = std::fabs(double(i) - center) * posScale;
                if (pos >= double(kTableSteps)) continue;
                const double w = lookupKernel(tbl, pos);
                wSum += w;
                acc0 += w * double(in[size_t(i)]);
            }
            const double norm = wSum != 0.0 ? 1.0 / wSum : 0.0;
            dst[size_t(o)] = float(acc0 * norm);
        }
        return out;
    }

    std::vector<double> acc(static_cast<size_t>(channels));
    for (int64_t o = 0; o < outFrames; ++o) {
        const double center = double(o) * invRatio;
        const int64_t lo = std::max<int64_t>(0, int64_t(std::ceil(center - support)));
        const int64_t hi = std::min<int64_t>(inFrames - 1, int64_t(std::floor(center + support)));
        std::fill(acc.begin(), acc.end(), 0.0);
        double wSum = 0.0;
        for (int64_t i = lo; i <= hi; ++i) {
            const double pos = std::fabs(double(i) - center) * posScale;
            if (pos >= double(kTableSteps)) continue;
            const double w = lookupKernel(tbl, pos);
            wSum += w;
            const size_t base = size_t(i) * size_t(channels);
            for (int c = 0; c < channels; ++c) acc[size_t(c)] += w * double(in[base + size_t(c)]);
        }
        const double norm = wSum != 0.0 ? 1.0 / wSum : 0.0;
        const size_t obase = size_t(o) * size_t(channels);
        for (int c = 0; c < channels; ++c) dst[obase + size_t(c)] = float(acc[size_t(c)] * norm);
    }
    return out;
}

}  // namespace montage::web
