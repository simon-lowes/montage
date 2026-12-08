#include "YcbcrExact.h"

#include <atomic>
#include <cmath>

namespace montage {

namespace {
std::atomic<bool> gExact{false};
}

const std::vector<YcbcrMatrixInfo>& ycbcrMatrices() {
    static const std::vector<YcbcrMatrixInfo> m{
        {"bt601", "BT.601", 0.299, 0.114},
        {"bt709", "BT.709", 0.2126, 0.0722},
        {"bt2020", "BT.2020", 0.2627, 0.0593},
        {"smpte240m", "SMPTE 240M", 0.212, 0.087},
        {"fcc", "FCC", 0.30, 0.11},
    };
    return m;
}

const YcbcrMatrixInfo* findYcbcrMatrix(const std::string& id) {
    for (const YcbcrMatrixInfo& m : ycbcrMatrices())
        if (id == m.id) return &m;
    return nullptr;
}

void closedFormWeights(double kr, double kb, double& outKr, double& outKb) {
    outKr = kr, outKb = kb;
    for (const YcbcrMatrixInfo& m : ycbcrMatrices())
        if (std::fabs(m.kr - kr) < 1e-5 && std::fabs(m.kb - kb) < 1e-5) {
            outKr = m.kr, outKb = m.kb;
            return;
        }
}

YcbcrCoding ycbcrCoding(const YcbcrMatrixInfo& m, bool fullRange, int bits) { return {m.kr, m.kb, fullRange, bits}; }

YcbcrLevels ycbcrLevels(const YcbcrCoding& c) {
    const double unit = std::ldexp(1.0, c.bits - 8), top = double(ycbcrTopCode(c));
    if (c.fullRange) return {0, top, std::ldexp(1.0, c.bits - 1), top};
    return {16 * unit, 219 * unit, 128 * unit, 224 * unit};
}

void ycbcrToRgbExact(const YcbcrCoding& c, double y, double cb, double cr, double rgb[3]) {
    const YcbcrLevels l = ycbcrLevels(c);
    const double Y = (y - l.yOff) / l.yRange, Cb = (cb - l.cOff) / l.cRange, Cr = (cr - l.cOff) / l.cRange;
    const double kg = 1 - c.kr - c.kb;
    rgb[0] = Y + 2 * (1 - c.kr) * Cr;
    rgb[2] = Y + 2 * (1 - c.kb) * Cb;
    rgb[1] = (Y - c.kr * rgb[0] - c.kb * rgb[2]) / kg;
}

void rgbToYcbcrExact(const YcbcrCoding& c, double r, double g, double b, double ycbcr[3]) {
    const YcbcrLevels l = ycbcrLevels(c);
    const double Y = c.kr * r + (1 - c.kr - c.kb) * g + c.kb * b;
    ycbcr[0] = l.yOff + l.yRange * Y;
    ycbcr[1] = l.cOff + l.cRange * ((b - Y) / (2 * (1 - c.kb)));
    ycbcr[2] = l.cOff + l.cRange * ((r - Y) / (2 * (1 - c.kr)));
}

int roundCode(double v, int bits) {
    const double top = double((1 << bits) - 1);
    if (!(v > 0)) return 0;  // (NaN too)
    if (v >= top) return int(top);
    return int(std::floor(v + 0.5));
}

void setExactYcbcr(bool on) { gExact.store(on, std::memory_order_relaxed); }
bool exactYcbcr() { return gExact.load(std::memory_order_relaxed); }

}  // namespace montage
