#include "ScopeGrade.h"

#include <algorithm>
#include <cmath>

#include "core/Effects.h"
#include "media/Image.h"
#include "render/Processing.h"

namespace montage {

namespace {

// The control's limits, as the effect declares them.
void limits(const std::string& name, double& lo, double& hi) {
    lo = name.rfind("gain", 0) == 0 ? 0 : -1, hi = name.rfind("gain", 0) == 0 ? 4 : 1;
    if (const EffectInfo* info = findEffectInfo("color_correct"))
        for (const ParamInfo& p : info->params)
            if (p.name == name) lo = p.min, hi = p.max;
}

double valueOf(const Effect& cc, const std::string& name, FrameTime t) { return cc.p(name, t, name == "gain" || name.rfind("gain_", 0) == 0 ? 1 : 0); }

void setValue(Effect& cc, const std::string& name, FrameTime t, double v) {
    auto it = cc.params.find(name);
    if (it == cc.params.end()) it = cc.params.emplace(name, Param(valueOf(cc, name, t))).first;
    it->second.set(t, v);
}

double read(const double rgb[3], int channel, const double luma[3]) {
    return channel < 0 ? luma[0] * rgb[0] + luma[1] * rgb[1] + luma[2] * rgb[2] : rgb[channel];
}

// x in [lo, hi] where f, rising, reaches `want` (the nearer end when it does not).
template <class F>
double bisect(F f, double lo, double hi, double want, bool& reached) {
    const double flo = f(lo), fhi = f(hi);
    const bool rising = fhi >= flo;
    reached = (want >= std::min(flo, fhi) - 1e-7) && (want <= std::max(flo, fhi) + 1e-7);
    if (!reached) return (want < std::min(flo, fhi)) == rising ? lo : hi;
    for (int i = 0; i < 60; ++i) {
        const double mid = 0.5 * (lo + hi);
        if ((f(mid) < want) == rising) lo = mid;
        else hi = mid;
    }
    return 0.5 * (lo + hi);
}

// The input pixel the grade takes to `seen` (channel by channel, a few rounds for what saturation couples).
bool inputFor(const Effect& cc, FrameTime t, const double seen[3], double in[3]) {
    for (int i = 0; i < 3; ++i) in[i] = seen[i];
    bool all = true;
    for (int round = 0; round < 6; ++round) {
        all = true;
        for (int i = 0; i < 3; ++i) {
            bool ok = false;
            in[i] = bisect([&](double v) {
                double x[3] = {in[0], in[1], in[2]}, out[3];
                x[i] = v;
                gradePixel(cc, t, x, out);
                return out[i];
            }, -1.0, 4.0, seen[i], ok);
            all = all && ok;
        }
    }
    return all;
}

}  // namespace

ScopeRange scopeRangeAt(double level) { return level < 1.0 / 3 ? ScopeRange::Lift : level > 2.0 / 3 ? ScopeRange::Gain : ScopeRange::Gamma; }

const char* scopeRangeControl(ScopeRange r) { return r == ScopeRange::Lift ? "lift" : r == ScopeRange::Gamma ? "gamma" : "gain"; }

void gradePixel(const Effect& cc, FrameTime t, const double in[3], double out[3]) {
    Image img(1, 1);
    float* px = img.at(0, 0);
    px[0] = float(in[0]), px[1] = float(in[1]), px[2] = float(in[2]), px[3] = 1;
    applyVideoEffect(cc, t, img, 1.0);
    for (int i = 0; i < 3; ++i) out[i] = img.at(0, 0)[i];
}

void rgbOfYCbCr(const double luma[3], double y, double cb, double cr, double rgb[3]) {
    rgb[0] = y + 2 * (1 - luma[0]) * cr;
    rgb[2] = y + 2 * (1 - luma[2]) * cb;
    rgb[1] = (y - luma[0] * rgb[0] - luma[2] * rgb[2]) / luma[1];
}

bool solveLevelDrag(Effect& cc, FrameTime t, int channel, double from, double to, const double luma[3], ScopeRange* range) {
    const ScopeRange r = scopeRangeAt(from);
    if (range) *range = r;
    // The grey the grade takes to `from` in the channel read.
    bool ok = false;
    const double grey = bisect([&](double v) {
        const double x[3] = {v, v, v};
        double out[3];
        gradePixel(cc, t, x, out);
        return read(out, channel, luma);
    }, -1.0, 4.0, from, ok);
    if (!ok) return false;
    const std::string name = std::string(scopeRangeControl(r)) + (channel < 0 ? "" : channel == 0 ? "_r" : channel == 1 ? "_g" : "_b");
    double lo, hi;
    limits(name, lo, hi);
    Effect trial = cc;
    const double v = bisect([&](double value) {
        setValue(trial, name, t, value);
        const double x[3] = {grey, grey, grey};
        double out[3];
        gradePixel(trial, t, x, out);
        return read(out, channel, luma);
    }, lo, hi, to, ok);
    setValue(cc, name, t, v);
    return ok;
}

bool solveChromaDrag(Effect& cc, FrameTime t, double level, const double from[2], const double to[2], const double luma[3], ScopeRange* range) {
    const ScopeRange r = scopeRangeAt(level);
    if (range) *range = r;
    double seen[3], want[3], in[3];
    rgbOfYCbCr(luma, level, from[0], from[1], seen);
    rgbOfYCbCr(luma, level, to[0], to[1], want);
    if (!inputFor(cc, t, seen, in)) return false;
    static const char* kChannel[3] = {"_r", "_g", "_b"};
    bool all = true;
    for (int round = 0; round < 6; ++round) {
        all = true;
        for (int i = 0; i < 3; ++i) {
            const std::string name = std::string(scopeRangeControl(r)) + kChannel[i];
            double lo, hi;
            limits(name, lo, hi);
            bool ok = false;
            Effect trial = cc;
            const double v = bisect([&](double value) {
                setValue(trial, name, t, value);
                double out[3];
                gradePixel(trial, t, in, out);
                return out[i];
            }, lo, hi, want[i], ok);
            setValue(cc, name, t, v);
            all = all && ok;
        }
    }
    return all;
}

}  // namespace montage
