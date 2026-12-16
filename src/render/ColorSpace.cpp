#include "ColorSpace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>

#include "Ocio.h"
#include "Processing.h"

namespace montage {

namespace {

constexpr double kSdrWhiteNits = 203;  // BT.2408 reference white for HDR

// ---- PQ (SMPTE ST 2084) ----
constexpr double kM1 = 2610.0 / 16384, kM2 = 2523.0 / 4096 * 128, kC1 = 3424.0 / 4096, kC2 = 2413.0 / 4096 * 32,
                 kC3 = 2392.0 / 4096 * 32;
double pqToNits(double e) {
    e = std::clamp(e, 0.0, 1.0);
    const double p = std::pow(e, 1 / kM2);
    return 10000 * std::pow(std::max(p - kC1, 0.0) / (kC2 - kC3 * p), 1 / kM1);
}
double nitsToPq(double nits) {
    const double y = std::pow(std::clamp(nits / 10000, 0.0, 1.0), kM1);
    return std::pow((kC1 + kC2 * y) / (1 + kC3 * y), kM2);
}

// ---- HLG (BT.2100), scene light 0..1 ----
constexpr double kHa = 0.17883277, kHb = 1 - 4 * kHa, kHc = 0.55991073;  // c = 0.5 - a ln(4a)
double hlgInverseOetf(double v) {
    v = std::clamp(v, 0.0, 1.0);
    return v <= 0.5 ? v * v / 3 : (std::exp((v - kHc) / kHa) + kHb) / 12;
}
double hlgOetf(double e) {
    e = std::max(e, 0.0);
    return e <= 1.0 / 12 ? std::sqrt(3 * e) : kHa * std::log(12 * e - kHb) + kHc;
}
constexpr double kHlgPeak = 1000, kHlgGamma = 1.2;

double srgbToLinear(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
double linearToSrgb(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; }

// ---- Camera log curves: code value <-> scene linear (18 % grey = 0.18) ----
double slog3ToLinear(double v) {
    const double x = v * 1023;
    return x >= 171.2102946929 ? std::pow(10.0, (x - 420) / 261.5) * 0.19 - 0.01 : (x - 95) * 0.01125 / (171.2102946929 - 95);
}
double linearToSlog3(double l) {
    return l >= 0.01125 ? (420 + std::log10((l + 0.01) / 0.19) * 261.5) / 1023 : (l * (171.2102946929 - 95) / 0.01125 + 95) / 1023;
}
constexpr double kL3cut = 0.010591, kL3a = 5.555556, kL3b = 0.052272, kL3c = 0.247190, kL3d = 0.385537, kL3e = 5.367655,
                 kL3f = 0.092809;
double logc3ToLinear(double t) { return t > kL3e * kL3cut + kL3f ? (std::pow(10.0, (t - kL3d) / kL3c) - kL3b) / kL3a : (t - kL3f) / kL3e; }
double linearToLogc3(double x) { return x > kL3cut ? kL3c * std::log10(kL3a * x + kL3b) + kL3d : kL3e * x + kL3f; }
const double kL4a = (std::pow(2.0, 18) - 16) / 117.45, kL4b = (1023.0 - 95) / 1023, kL4c = 95.0 / 1023;
const double kL4s = (7 * std::log(2.0) * std::pow(2.0, 7 - 14 * kL4c / kL4b)) / (kL4a * kL4b);
const double kL4t = (std::pow(2.0, 14 * (-kL4c / kL4b) + 6) - 64) / kL4a;
double logc4ToLinear(double e) { return e >= 0 ? (std::pow(2.0, 14 * (e - kL4c) / kL4b + 6) - 64) / kL4a : e * kL4s + kL4t; }
double linearToLogc4(double x) { return x >= kL4t ? (std::log2(kL4a * x + 64) - 6) / 14 * kL4b + kL4c : (x - kL4t) / kL4s; }
double vlogToLinear(double v) { return v < 0.181 ? (v - 0.125) / 5.6 : std::pow(10.0, (v - 0.598206) / 0.241514) - 0.00873; }
double linearToVlog(double l) { return l < 0.01 ? 5.6 * l + 0.125 : 0.241514 * std::log10(l + 0.00873) + 0.598206; }
double clog3ToLinear(double v) {
    double x;
    if (v < 0.097465473) x = -(std::pow(10.0, (0.12783901 - v) / 0.36726845) - 1) / 14.98325;
    else if (v <= 0.15277891) x = (v - 0.12512219) / 1.9754798;
    else x = (std::pow(10.0, (v - 0.12240537) / 0.36726845) - 1) / 14.98325;
    return x * 0.9;
}
double linearToClog3(double l) {
    const double x = l / 0.9;
    if (x < -0.014) return -0.36726845 * std::log10(-x * 14.98325 + 1) + 0.12783901;
    if (x <= 0.014) return 1.9754798 * x + 0.12512219;
    return 0.36726845 * std::log10(x * 14.98325 + 1) + 0.12240537;
}
// The makers' published curves (Apple Log Profile white paper, DJI D-Log, Fujifilm F-Log2 and
// Nikon N-Log data sheets, RED Log3G10 v3, Blackmagic Film Gen 5 and DaVinci Intermediate),
// checked against colour-science.
constexpr double kAlR0 = -0.05641088, kAlRt = 0.01, kAlC = 47.28711236, kAlB = 0.00964052, kAlG = 0.08550479, kAlBeta = 0.69336945;
double linearToAppleLog(double r) {
    if (r >= kAlRt) return kAlG * std::log2(r + kAlB) + kAlBeta;
    return r >= kAlR0 ? kAlC * (r - kAlR0) * (r - kAlR0) : 0.0;
}
double appleLogToLinear(double p) {
    const double pt = kAlC * (kAlRt - kAlR0) * (kAlRt - kAlR0);
    if (p >= pt) return std::pow(2.0, (p - kAlBeta) / kAlG) - kAlB;
    return p >= 0 ? std::sqrt(p / kAlC) + kAlR0 : kAlR0;
}
double linearToDlog(double x) { return x <= 0.0078 ? 6.025 * x + 0.0929 : std::log10(x * 0.9892 + 0.0108) * 0.256663 + 0.584555; }
double dlogToLinear(double y) { return y <= 0.14 ? (y - 0.0929) / 6.025 : (std::pow(10.0, 3.89616 * y - 2.27752) - 0.0108) / 0.9892; }
constexpr double kF2a = 5.555556, kF2b = 0.064829, kF2c = 0.245281, kF2d = 0.384316, kF2e = 8.799461, kF2f = 0.092864, kF2cut1 = 0.000889,
                 kF2cut2 = 0.100686;
double linearToFlog2(double x) { return x >= kF2cut1 ? kF2c * std::log10(kF2a * x + kF2b) + kF2d : kF2e * x + kF2f; }
double flog2ToLinear(double y) { return y >= kF2cut2 ? (std::pow(10.0, (y - kF2d) / kF2c) - kF2b) / kF2a : (y - kF2f) / kF2e; }
constexpr double kNa = 650.0 / 1023, kNb = 0.0075, kNc = 150.0 / 1023, kNd = 619.0 / 1023, kNcut1 = 0.328, kNcut2 = 452.0 / 1023;
double linearToNlog(double y) { return y < kNcut1 ? kNa * std::cbrt(y + kNb) : kNc * std::log(y) + kNd; }
double nlogToLinear(double x) { return x < kNcut2 ? std::pow(x / kNa, 3) - kNb : std::exp((x - kNd) / kNc); }
double linearToLog3g10(double x) {
    x += 0.01;
    return x < 0 ? x * 15.1927 : 0.224282 * std::log10(x * 155.975327 + 1);
}
double log3g10ToLinear(double y) { return y < 0 ? y / 15.1927 - 0.01 : (std::pow(10.0, y / 0.224282) - 1) / 155.975327 - 0.01; }
constexpr double kG5a = 0.08692876065491224, kG5b = 0.005494072432257808, kG5c = 0.5300133392291939, kG5d = 8.283605932402494,
                 kG5e = 0.09246575342465753, kG5cut = 0.005;
double linearToBmdGen5(double x) { return x < kG5cut ? kG5d * x + kG5e : kG5a * std::log(x + kG5b) + kG5c; }
double bmdGen5ToLinear(double y) { return y < kG5d * kG5cut + kG5e ? (y - kG5e) / kG5d : std::exp((y - kG5c) / kG5a) - kG5b; }
constexpr double kDiA = 0.0075, kDiB = 7.0, kDiC = 0.07329248, kDiM = 10.44426855, kDiLinCut = 0.00262409, kDiLogCut = 0.02740668;
double linearToDavinciIntermediate(double x) { return x <= kDiLinCut ? x * kDiM : (std::log2(x + kDiA) + kDiB) * kDiC; }
double davinciIntermediateToLinear(double y) { return y <= kDiLogCut ? y / kDiM : std::pow(2.0, y / kDiC - kDiB) - kDiA; }

// GoPro's log curves: V = ln(L (b - 1) + 1) / ln b over sensor linear L (1 = clip), with 18 % grey at L = 0.0517
// (0.18 x 2^-1.8: GP-Log2's white paper), so scene reflectance is L x 2^1.8 (assumed alike for GP-Log).
constexpr double kGoProGrey = 3.4822022531844965;  // 2^1.8
double linearToGoPro(double x, double b) { return std::log(std::max(x / kGoProGrey * (b - 1) + 1, 1e-9)) / std::log(b); }
double goProToLinear(double v, double b) { return (std::pow(b, v) - 1) / (b - 1) * kGoProGrey; }
// Leica L-Log (L-Log Reference Manual 1.6; the two pieces meet at 0.006 encoding and 0.138 decoding, as published).
double linearToLlog(double x) { return x <= 0.006 ? 8 * x + 0.09 : 0.27 * std::log10(1.3 * x + 0.0115) + 0.6; }
double llogToLinear(double v) { return v <= 0.138 ? (v - 0.09) / 8 : (std::pow(10.0, (v - 0.6) / 0.27) - 0.0115) / 1.3; }

// Canon Log 2 (Canon's "Canon Log Gamma Curves" and the ACES input transform; 18 % grey at 0.9 x the curve's
// linear, as Canon Log 3).
double clog2ToLinear(double v) {
    const double x = v < 0.092864125 ? -(std::pow(10.0, (0.092864125 - v) / 0.24136077) - 1) / 87.09937546
                                     : (std::pow(10.0, (v - 0.092864125) / 0.24136077) - 1) / 87.09937546;
    return x * 0.9;
}
double linearToClog2(double l) {
    const double x = l / 0.9;
    return x < 0 ? -0.24136077 * std::log10(-x * 87.09937546 + 1) + 0.092864125 : 0.24136077 * std::log10(x * 87.09937546 + 1) + 0.092864125;
}
// Sony S-Log2: the S-Log curve of Sony's S-Log white paper, y = 0.432699 log10(t + 0.037584) + 0.616596 + 0.03 over
// t = reflectance / 0.9 (a straight line of slope 5 below t = 0), taken over 155/219 of the light and written as
// legal-range 10-bit codes (64 to 940), as Sony's S-Log2 technical summary and its ACES input transforms have it:
// 18 % grey at code 347, 90 % white at 582.
constexpr double kSl2Toe = 0.030001222851889303;
double linearToSlog2(double l) {
    const double t = l * 155.0 / 219 / 0.9;
    const double y = t >= 0 ? 0.432699 * std::log10(t + 0.037584) + 0.616596 + 0.03 : 5 * t + kSl2Toe;
    return (y * 876 + 64) / 1023;
}
double slog2ToLinear(double v) {
    const double y = (v * 1023 - 64) / 876;
    const double t = y >= kSl2Toe ? std::pow(10.0, (y - 0.616596 - 0.03) / 0.432699) - 0.037584 : (y - kSl2Toe) / 5;
    return t * 0.9 * 219 / 155;
}
// Fujifilm F-Log (the F-Log Data Sheet): full-range codes, 0 % at 95 of 1023, 18 % grey at 470.
constexpr double kFla = 0.555556, kFlb = 0.009468, kFlc = 0.344676, kFld = 0.790453, kFle = 8.735631, kFlf = 0.092864,
                 kFlcut1 = 0.00089, kFlcut2 = 0.100537775223865;
double linearToFlog(double x) { return x >= kFlcut1 ? kFlc * std::log10(kFla * x + kFlb) + kFld : kFle * x + kFlf; }
double flogToLinear(double y) { return y >= kFlcut2 ? (std::pow(10.0, (y - kFld) / kFlc) - kFlb) / kFla : (y - kFlf) / kFle; }
// Insta360 I-Log (Insta360's I-Log white paper, June 2026): full-range codes, 0 % at 0.0905593, 18 % grey at 0.422003
// and 2200 % at 1.0; the pieces meet at 0.01104854 encoding and 0.154402 decoding, as published.
constexpr double kIla = 5.77837328, kIlb = 0.09055934, kIld = 0.623992, kIle = 0.280055, kIlth = 0.01;
double linearToIlog(double x) { return x > 0.01104854 ? kIld + kIle * std::log10(x + kIlth) : kIla * x + kIlb; }
double ilogToLinear(double y) { return y < 0.154402 ? (y - kIlb) / kIla : std::pow(10.0, (y - kIld) / kIle) - kIlth; }
// Adobe RGB (1998): a pure power of 563/256.
constexpr double kAdobeGamma = 563.0 / 256;

// ADX (the Academy's ADX input transforms): code value to channel-dependent density (CDD), to channel-independent
// density (CID) through a matrix, to log exposure through the published table (and a straight line above it), and
// exposure to ACES2065-1 through a second matrix. Both matrices' rows sum to one, so a neutral stays neutral.
constexpr double kAdxCddToCid[9] = {0.75573, 0.22197, 0.02230, 0.05901, 0.96928, -0.02829, 0.16134, 0.07406, 0.76460};
constexpr double kAdxExpToAces[9] = {0.72286, 0.12630, 0.15084, 0.11923, 0.76418, 0.11659, 0.01427, 0.08213, 0.90359};
constexpr double kAdxTable[11][2] = {{-0.19, -6.0},          {0.01, -2.721718645},  {0.028, -2.521718645}, {0.054, -2.321718645},
                                     {0.095, -2.121718645},  {0.145, -1.921718645}, {0.22, -1.721718645},  {0.3, -1.521718645},
                                     {0.4, -1.321718645},    {0.5, -1.121718645},   {0.6, -0.926545676714876}};
const double kAdxRef = (7120.0 - 1520.0) / 8000.0 * (100.0 / 55.0) - std::log10(0.18);
double adxScale(Transfer t) { return t == Transfer::Adx16 ? 65535.0 / 8000 : 1023.0 / 500; }
double adxOffset(Transfer t) { return t == Transfer::Adx16 ? 1520.0 / 8000 : 95.0 / 500; }
double adxLogExposure(double cid) {
    if (cid > 0.6) return 100.0 / 55 * cid - kAdxRef;
    int i = 0;
    while (i < 9 && cid > kAdxTable[i + 1][0]) ++i;  // (the first and last pieces carry on beyond the table)
    return kAdxTable[i][1] + (cid - kAdxTable[i][0]) * (kAdxTable[i + 1][1] - kAdxTable[i][1]) / (kAdxTable[i + 1][0] - kAdxTable[i][0]);
}
double adxDensity(double logE) {
    if (logE > adxLogExposure(0.6)) return (logE + kAdxRef) * 55 / 100;
    int i = 0;
    while (i < 9 && logE > kAdxTable[i + 1][1]) ++i;
    return kAdxTable[i][0] + (logE - kAdxTable[i][1]) * (kAdxTable[i + 1][0] - kAdxTable[i][0]) / (kAdxTable[i + 1][1] - kAdxTable[i][1]);
}
// On a neutral (all three channels alike).
double adxToLinear(Transfer t, double v) { return std::pow(10.0, adxLogExposure(v * adxScale(t) - adxOffset(t))); }
double linearToAdx(Transfer t, double l) { return (adxDensity(std::log10(std::max(l, 1e-10))) + adxOffset(t)) / adxScale(t); }
bool isAdx(Transfer t) { return t == Transfer::Adx10 || t == Transfer::Adx16; }

double acescctToLinear(double v) {
    if (v <= 0.155251141552511) return (v - 0.0729055341958355) / 10.5402377416545;
    return std::min(65504.0, std::pow(2.0, v * 17.52 - 9.72));
}
double linearToAcescct(double l) { return l <= 0.0078125 ? 10.5402377416545 * l + 0.0729055341958355 : (std::log2(l) + 9.72) / 17.52; }

// ---- Primaries ----
struct Chroma {
    double rx, ry, gx, gy, bx, by, wx, wy;
};
Chroma chroma(Primaries p) {
    constexpr double wx = 0.3127, wy = 0.3290;
    switch (p) {
        case Primaries::Bt709: return {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, wx, wy};
        case Primaries::Bt2020: return {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, wx, wy};
        case Primaries::P3D65: return {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, wx, wy};
        case Primaries::SGamut3Cine: return {0.766, 0.275, 0.225, 0.800, 0.089, -0.087, wx, wy};
        case Primaries::AlexaWideGamut3: return {0.684, 0.313, 0.221, 0.848, 0.0861, -0.102, wx, wy};
        case Primaries::AlexaWideGamut4: return {0.7347, 0.2653, 0.1424, 0.8576, 0.0991, -0.0308, wx, wy};
        case Primaries::VGamut: return {0.730, 0.280, 0.165, 0.840, 0.100, -0.030, wx, wy};
        case Primaries::CinemaGamut: return {0.740, 0.270, 0.170, 1.140, 0.080, -0.100, wx, wy};
        case Primaries::Ap1: return {0.713, 0.293, 0.165, 0.830, 0.128, 0.044, 0.32168, 0.33767};
        case Primaries::Ap0: return {0.7347, 0.2653, 0.0, 1.0, 0.0001, -0.077, 0.32168, 0.33767};
        case Primaries::SGamut3: return {0.730, 0.280, 0.140, 0.855, 0.100, -0.050, wx, wy};
        case Primaries::DGamut: return {0.71, 0.31, 0.21, 0.88, 0.09, -0.08, wx, wy};
        case Primaries::RedWideGamut: return {0.780308, 0.304253, 0.121595, 1.493994, 0.095612, -0.084589, wx, wy};
        case Primaries::BmdWideGamut: return {0.7177215, 0.3171181, 0.2280410, 0.8615690, 0.1005841, -0.0820452, 0.3127170, 0.3290312};
        case Primaries::DavinciWideGamut: return {0.8000, 0.3130, 0.1682, 0.9877, 0.0790, -0.1155, wx, wy};
        case Primaries::AppleWideGamut: return {0.725, 0.301, 0.221, 0.814, 0.068, -0.076, wx, wy};  // Apple Gamut (Apple Log 2)
        case Primaries::AdobeRgb: return {0.64, 0.33, 0.21, 0.71, 0.15, 0.06, wx, wy};
        case Primaries::SGamut3Venice:      // (by Sony's matrices to ACES, primariesToXyz)
        case Primaries::SGamut3CineVenice: break;
    }
    return chroma(Primaries::Bt709);
}

void invert3(const double m[9], double out[9]) {
    const double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    const double k = 1 / det;
    out[0] = (e * i - f * h) * k, out[1] = (c * h - b * i) * k, out[2] = (b * f - c * e) * k;
    out[3] = (f * g - d * i) * k, out[4] = (a * i - c * g) * k, out[5] = (c * d - a * f) * k;
    out[6] = (d * h - e * g) * k, out[7] = (b * g - a * h) * k, out[8] = (a * e - b * d) * k;
}
void mul3(const double a[9], const double b[9], double out[9]) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) out[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
}
void rgbToXyz(const Chroma& p, double m[9]) {
    auto xyz = [](double x, double y, double out[3]) {
        out[0] = x / y;
        out[1] = 1;
        out[2] = (1 - x - y) / y;
    };
    double r[3], g[3], b[3], w[3];
    xyz(p.rx, p.ry, r), xyz(p.gx, p.gy, g), xyz(p.bx, p.by, b), xyz(p.wx, p.wy, w);
    const double base[9] = {r[0], g[0], b[0], r[1], g[1], b[1], r[2], g[2], b[2]};
    double inv[9];
    invert3(base, inv);
    const double s[3] = {inv[0] * w[0] + inv[1] * w[1] + inv[2] * w[2], inv[3] * w[0] + inv[4] * w[1] + inv[5] * w[2],
                         inv[6] * w[0] + inv[7] * w[1] + inv[8] * w[2]};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col) m[row * 3 + col] = base[row * 3 + col] * s[col];
}
// Bradford chromatic adaptation between two whites.
void bradford(double wx1, double wy1, double wx2, double wy2, double m[9]) {
    static const double B[9] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
    double Binv[9];
    invert3(B, Binv);
    auto cone = [&](double x, double y, double out[3]) {
        const double X = x / y, Y = 1, Z = (1 - x - y) / y;
        for (int i = 0; i < 3; ++i) out[i] = B[i * 3] * X + B[i * 3 + 1] * Y + B[i * 3 + 2] * Z;
    };
    double s[3], d[3];
    cone(wx1, wy1, s);
    cone(wx2, wy2, d);
    const double D[9] = {d[0] / s[0], 0, 0, 0, d[1] / s[1], 0, 0, 0, d[2] / s[2]};
    double t[9];
    mul3(D, B, t);
    mul3(Binv, t, m);
}

double luminance2020(double r, double g, double b) { return 0.2627 * r + 0.6780 * g + 0.0593 * b; }

// A colour's code values to linear light and back, its three channels together (ADX's densities mix them; every other
// curve is a channel's own).
void decode3(Transfer t, const float v[3], double l[3]) {
    if (!isAdx(t)) {
        for (int i = 0; i < 3; ++i) l[i] = toLinear(t, v[i]);
        return;
    }
    double cdd[3], e[3];
    for (int i = 0; i < 3; ++i) cdd[i] = v[i] * adxScale(t) - adxOffset(t);
    for (int r = 0; r < 3; ++r)
        e[r] = std::pow(10.0, adxLogExposure(kAdxCddToCid[r * 3] * cdd[0] + kAdxCddToCid[r * 3 + 1] * cdd[1] + kAdxCddToCid[r * 3 + 2] * cdd[2]));
    for (int r = 0; r < 3; ++r) l[r] = kAdxExpToAces[r * 3] * e[0] + kAdxExpToAces[r * 3 + 1] * e[1] + kAdxExpToAces[r * 3 + 2] * e[2];
}
void encode3(Transfer t, const double l[3], double v[3]) {
    if (!isAdx(t)) {
        for (int i = 0; i < 3; ++i) v[i] = fromLinear(t, l[i]);
        return;
    }
    static const auto inverses = [] {
        std::array<double, 18> m{};
        invert3(kAdxExpToAces, m.data());
        invert3(kAdxCddToCid, m.data() + 9);
        return m;
    }();
    const double* toExp = inverses.data();
    const double* toCdd = inverses.data() + 9;
    double cid[3];
    for (int r = 0; r < 3; ++r) {
        const double e = toExp[r * 3] * l[0] + toExp[r * 3 + 1] * l[1] + toExp[r * 3 + 2] * l[2];
        cid[r] = adxDensity(std::log10(std::max(e, 1e-10)));
    }
    for (int r = 0; r < 3; ++r) v[r] = ((toCdd[r * 3] * cid[0] + toCdd[r * 3 + 1] * cid[1] + toCdd[r * 3 + 2] * cid[2]) + adxOffset(t)) / adxScale(t);
}

}  // namespace

const std::vector<ColorSpace>& colorSpaces() {
    static const std::vector<ColorSpace> spaces = {
        {"rec709", "Rec.709 (SDR video)", Primaries::Bt709, Transfer::Bt1886, false},
        {"srgb", "sRGB", Primaries::Bt709, Transfer::Srgb, false},
        {"rec2020", "Rec.2020 (SDR)", Primaries::Bt2020, Transfer::Bt1886, false},
        {"p3d65", "Display P3", Primaries::P3D65, Transfer::Srgb, false},
        {"rec2100pq", "Rec.2100 PQ (HDR10)", Primaries::Bt2020, Transfer::Pq, false},
        {"rec2100hlg", "Rec.2100 HLG", Primaries::Bt2020, Transfer::Hlg, false},
        {"p3d65pq", "P3-D65 PQ (HDR mastering)", Primaries::P3D65, Transfer::Pq, false},
        {"adobergb", "Adobe RGB (1998)", Primaries::AdobeRgb, Transfer::Gamma22, false},
        {"slog3-sgamut3cine", "Sony S-Log3 / S-Gamut3.Cine", Primaries::SGamut3Cine, Transfer::SLog3, true},
        {"logc3-awg3", "ARRI LogC3 / ALEXA Wide Gamut 3", Primaries::AlexaWideGamut3, Transfer::LogC3, true},
        {"logc4-awg4", "ARRI LogC4 / ALEXA Wide Gamut 4", Primaries::AlexaWideGamut4, Transfer::LogC4, true},
        {"vlog-vgamut", "Panasonic V-Log / V-Gamut", Primaries::VGamut, Transfer::VLog, true},
        {"clog3-cinemagamut", "Canon Log 3 / Cinema Gamut", Primaries::CinemaGamut, Transfer::CLog3, true},
        {"clog2-cinemagamut", "Canon Log 2 / Cinema Gamut", Primaries::CinemaGamut, Transfer::CLog2, true},
        {"slog3-sgamut3", "Sony S-Log3 / S-Gamut3", Primaries::SGamut3, Transfer::SLog3, true},
        {"slog2-sgamut", "Sony S-Log2 / S-Gamut", Primaries::SGamut3, Transfer::SLog2, true},
        {"slog3-sgamut3venice", "Sony S-Log3 / S-Gamut3 (VENICE)", Primaries::SGamut3Venice, Transfer::SLog3, true},
        {"slog3-sgamut3cinevenice", "Sony S-Log3 / S-Gamut3.Cine (VENICE)", Primaries::SGamut3CineVenice, Transfer::SLog3, true},
        {"applelog-rec2020", "Apple Log (iPhone) / Rec.2020", Primaries::Bt2020, Transfer::AppleLog, true},
        {"applelog2-applewg", "Apple Log 2 (iPhone 17 Pro) / Apple Gamut", Primaries::AppleWideGamut, Transfer::AppleLog, true},
        {"dlog-dgamut", "DJI D-Log / D-Gamut", Primaries::DGamut, Transfer::DLog, true},
        {"flog2-fgamut", "Fujifilm F-Log2 / F-Gamut", Primaries::Bt2020, Transfer::FLog2, true},
        {"flog-fgamut", "Fujifilm F-Log / F-Gamut", Primaries::Bt2020, Transfer::FLog, true},
        {"nlog-ngamut", "Nikon N-Log / N-Gamut", Primaries::Bt2020, Transfer::NLog, true},
        {"log3g10-rwg", "RED Log3G10 / REDWideGamutRGB", Primaries::RedWideGamut, Transfer::Log3G10, true},
        {"bmdfilm5-bmdwg", "Blackmagic Film Gen 5 / Wide Gamut", Primaries::BmdWideGamut, Transfer::BmdFilmGen5, true},
        {"gplog-rec709", "GoPro GP-Log / Rec.709", Primaries::Bt709, Transfer::GoProLog, true},
        {"gplog2-rec2020", "GoPro GP-Log2 / Rec.2020", Primaries::Bt2020, Transfer::GoProLog2, true},
        {"llog-rec2020", "Leica L-Log / Rec.2020", Primaries::Bt2020, Transfer::LLog, true},
        {"ilog-rec2020", "Insta360 I-Log / Rec.2020", Primaries::Bt2020, Transfer::ILog, true},
        {"di-dwg", "DaVinci Intermediate / Wide Gamut", Primaries::DavinciWideGamut, Transfer::DavinciIntermediate, true},
        {"adx10", "ADX10 (film scan, 10-bit printing density)", Primaries::Ap0, Transfer::Adx10, true},
        {"adx16", "ADX16 (film scan, 16-bit printing density)", Primaries::Ap0, Transfer::Adx16, true},
        {"acescct", "ACEScct", Primaries::Ap1, Transfer::AcesCct, true},
        {"aces2065-1", "ACES2065-1 (linear AP0)", Primaries::Ap0, Transfer::Linear, true},
        {"acescg", "ACEScg (linear AP1)", Primaries::Ap1, Transfer::Linear, true},
        {"linear-rec709", "Linear Rec.709 (scene)", Primaries::Bt709, Transfer::Linear, true},
    };
    return spaces;
}

const ColorSpace* findColorSpace(const std::string& id) {
    for (const auto& c : colorSpaces())
        if (c.id == id) return &c;
    if (id.size() > 8 && id.compare(id.size() - 8, 8, "+display") == 0) {
        // (one "+display" on a listed space only, so a crafted id can't recurse)
        const std::string baseId = id.substr(0, id.size() - 8);
        for (const auto& c : colorSpaces())
            if (c.id == baseId) return c.sceneReferred ? &displayLightOf(c) : nullptr;
        return nullptr;
    }
    // Linear light in primaries no listed space has (an OpenEXR's interop ID can name one, and media keep it)
    if (id.rfind("linear:", 0) == 0 && id.size() > 7 && id.size() <= 9 && std::all_of(id.begin() + 7, id.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        const int p = std::stoi(id.substr(7));
        return p >= 0 && p <= int(Primaries::AdobeRgb) ? &linearColorSpace(Primaries(p)) : nullptr;
    }
    // (an SDR space with a tone mapping)
    const size_t plus = id.find('+');
    ToneMapping t;
    if (plus == std::string::npos || !parseToneMapping(id.substr(plus + 1), t) || t == ToneMapping::Montage) return nullptr;
    const ColorSpace* base = findColorSpace(id.substr(0, plus));
    if (!base || base->hdr() || base->sceneReferred) return nullptr;
    return &withToneMapping(*base, t);
}

const char* toneMappingId(ToneMapping t) {
    switch (t) {
        case ToneMapping::Montage: return "";
        case ToneMapping::Bt2446A: return "bt2446a";
        case ToneMapping::Bt2446C: return "bt2446c";
    }
    return "";
}

bool parseToneMapping(const std::string& id, ToneMapping& out) {
    for (ToneMapping t : {ToneMapping::Montage, ToneMapping::Bt2446A, ToneMapping::Bt2446C})
        if (id == toneMappingId(t)) {
            out = t;
            return true;
        }
    return false;
}

const ColorSpace& displayLightOf(const ColorSpace& s) {
    if (!s.sceneReferred) return s;
    // (made once each, kept for the life of the program: callers hold them by reference)
    static std::mutex m;
    static std::map<std::string, std::unique_ptr<ColorSpace>> made;
    std::lock_guard lock(m);
    auto& slot = made[s.id];
    if (!slot) {
        slot = std::make_unique<ColorSpace>(s);
        slot->id = s.id + "+display";
        std::string label = s.label;
        if (const size_t at = label.find(" (scene)"); at != std::string::npos) label.erase(at, 8);
        slot->label = label + ", display light";
        slot->sceneReferred = false;
    }
    return *slot;
}

const ColorSpace& withToneMapping(const ColorSpace& s, ToneMapping t) {
    if (s.hdr() || s.sceneReferred || s.toneMapping == t || s.id.ends_with("+display")) return s;
    const ColorSpace* base = findColorSpace(s.id.substr(0, s.id.find('+')));
    if (!base) return s;
    if (t == ToneMapping::Montage) return *base;
    // (made once each, kept for the life of the program: callers hold them by reference)
    static std::mutex m;
    static std::map<std::string, std::unique_ptr<ColorSpace>> made;
    const std::string id = base->id + "+" + toneMappingId(t);
    std::lock_guard lock(m);
    auto& slot = made[id];
    if (!slot) {
        slot = std::make_unique<ColorSpace>(*base);
        slot->id = id;
        slot->label = base->label + (t == ToneMapping::Bt2446A ? " (BT.2446 A)" : " (BT.2446 C)");
        slot->toneMapping = t;
    }
    return *slot;
}

bool sameColorSpace(const ColorSpace& a, const ColorSpace& b) {
    // (a tone mapping is the same space; a scene-referred space's display light is not: it is read another way)
    if (a.id == b.id) return true;
    if (a.id.ends_with("+display") || b.id.ends_with("+display")) return false;
    return a.id.substr(0, a.id.find('+')) == b.id.substr(0, b.id.find('+'));
}

std::string colorSpaceFromTags(const std::string& primaries, const std::string& transfer) {
    if (transfer == "smpte2084") return "rec2100pq";
    if (transfer == "arib-std-b67") return "rec2100hlg";
    if (primaries == "bt2020") return "rec2020";
    if (primaries == "smpte432") return "p3d65";
    // sRGB-tagged files are read as Rec.709, as editors conventionally do.
    return "rec709";
}

std::vector<const ColorSpace*> displayColorSpaces() {
    std::vector<const ColorSpace*> out;
    for (const auto& c : colorSpaces())
        if (!c.sceneReferred) out.push_back(&c);
    return out;
}

const ColorSpace& rec709Space() { return colorSpaces().front(); }

const ColorSpace& mediaColorSpace(const MediaItem& m) {
    if (const ColorSpace* c = findColorSpace(m.colorOverride)) return *c;
    if (const ColorSpace* c = findColorSpace(m.colorSpace)) return *c;
    return rec709Space();
}

const ColorSpace& sequenceColorSpace(const Sequence& s) {
    const ColorSpace* c = findColorSpace(s.colorSpace);
    return c && !c->sceneReferred && !c->id.ends_with("+display") ? *c : rec709Space();
}

std::vector<const ColorSpace*> workingColorSpaces() {
    std::vector<const ColorSpace*> out;
    for (const auto& c : colorSpaces())
        if (c.sceneReferred && !isAdx(c.transfer)) out.push_back(&c);  // (ADX's channels mix: not graded in)
    return out;
}

const ColorSpace& workingColorSpace(const Sequence& s) {
    const ColorSpace* c = s.workingSpace.empty() ? nullptr : findColorSpace(s.workingSpace);
    return c && c->sceneReferred ? *c : sequenceColorSpace(s);
}

bool sceneReferredWorking(const Sequence& s) { return workingColorSpace(s).sceneReferred; }

namespace {
// Spaces made for primaries the list has no linear (or ACEScct-curved) space in; kept for good (references stay valid).
const ColorSpace& madeSpace(Primaries p, Transfer t, const char* stem, const char* label) {
    static std::mutex m;
    static std::map<std::pair<int, int>, ColorSpace> made;
    std::lock_guard lock(m);
    auto [it, fresh] = made.try_emplace({int(p), int(t)});
    if (fresh) it->second = {std::string(stem) + std::to_string(int(p)), label, p, t, true};
    return it->second;
}
}  // namespace

const ColorSpace& linearColorSpace(Primaries p) {
    for (const auto& c : colorSpaces())
        if (c.transfer == Transfer::Linear && c.primaries == p) return c;
    return madeSpace(p, Transfer::Linear, "linear:", "Linear (scene)");
}

namespace {
// Linear light in each primaries, by its interop ID (the Forum's where it has one, else OpenColorIO's Studio config's).
const char* linearInteropId(Primaries p) {
    switch (p) {
        case Primaries::Bt709: return "lin_rec709_scene";
        case Primaries::Bt2020: return "lin_rec2020_scene";
        case Primaries::P3D65: return "lin_p3d65_scene";
        case Primaries::Ap1: return "lin_ap1_scene";
        case Primaries::Ap0: return "lin_ap0_scene";
        case Primaries::AdobeRgb: return "lin_adobergb_scene";
        case Primaries::SGamut3: return "ocio:lin_sgamut3_scene";
        case Primaries::SGamut3Cine: return "ocio:lin_sgamut3cine_scene";
        case Primaries::SGamut3Venice: return "ocio:lin_sgamut3venice_scene";
        case Primaries::SGamut3CineVenice: return "ocio:lin_sgamut3cinevenice_scene";
        case Primaries::AlexaWideGamut3: return "ocio:lin_awg3_scene";
        case Primaries::AlexaWideGamut4: return "ocio:lin_awg4_scene";
        case Primaries::VGamut: return "ocio:lin_vgamut_scene";
        case Primaries::CinemaGamut: return "ocio:lin_cgamutd55_scene";
        case Primaries::DGamut: return "ocio:lin_dgamut_scene";
        case Primaries::RedWideGamut: return "ocio:lin_rwg_scene";
        case Primaries::BmdWideGamut: return "ocio:lin_bmdwg5_scene";
        case Primaries::DavinciWideGamut: return "ocio:lin_dwg_scene";
        case Primaries::AppleWideGamut: return "ocio:lin_applewg_scene";
    }
    return nullptr;
}
// Montage's spaces by their interop IDs (the Color Interop Forum's recommendations for textures and for displays, and
// OpenColorIO-Config-ACES's Studio config mapping for camera spaces).
const std::pair<const char*, const char*> kInteropIds[] = {
    {"rec709", "g24_rec709_display"},
    {"srgb", "srgb_rec709_display"},
    {"p3d65", "srgb_p3d65_display"},
    {"rec2100pq", "pq_rec2020_display"},
    {"rec2100hlg", "hlg_rec2020_display"},
    {"p3d65pq", "pq_p3d65_display"},
    {"adobergb", "g22_adobergb_display"},
    {"slog3-sgamut3cine", "ocio:slog3_sgamut3cine_scene"},
    {"slog3-sgamut3", "ocio:slog3_sgamut3_scene"},
    {"slog3-sgamut3venice", "ocio:slog3_sgamut3venice_scene"},
    {"slog3-sgamut3cinevenice", "ocio:slog3_sgamut3cinevenice_scene"},
    {"logc3-awg3", "ocio:arrilogc3_awg3_scene"},
    {"logc4-awg4", "ocio:arrilogc4_awg4_scene"},
    {"vlog-vgamut", "ocio:vlog_vgamut_scene"},
    {"clog3-cinemagamut", "ocio:canonlog3_cgamutd55_scene"},
    {"clog2-cinemagamut", "ocio:canonlog2_cgamutd55_scene"},
    {"applelog-rec2020", "ocio:applelog_rec2020_scene"},
    {"applelog2-applewg", "ocio:applelog_applewg_scene"},
    {"dlog-dgamut", "ocio:djilog_dgamut_scene"},
    {"log3g10-rwg", "ocio:redlog3g10_rwg_scene"},
    {"bmdfilm5-bmdwg", "ocio:bmdfilm5_wg5_scene"},
    {"di-dwg", "ocio:davinci_dwg_scene"},
    {"adx10", "ocio:adx10_apd_scene"},
    {"adx16", "ocio:adx16_apd_scene"},
    {"acescct", "ocio:acescct_ap1_scene"},
};
constexpr const char* kMontageNamespace = "montage:";
}  // namespace

std::string colorInteropId(const ColorSpace& s) {
    const ColorSpace* base = findColorSpace(s.id.substr(0, s.id.find('+')));  // (a tone mapping holds the same values)
    if (!base) {
        if (s.transfer == Transfer::Linear) return linearInteropId(s.primaries);  // (one made for its primaries)
        return {};
    }
    if (s.id.ends_with("+display")) return kMontageNamespace + s.id;
    if (base->transfer == Transfer::Linear) return linearInteropId(base->primaries);
    for (const auto& [id, interop] : kInteropIds)
        if (base->id == id) return interop;
    return kMontageNamespace + base->id;
}

const ColorSpace* colorSpaceForInteropId(const std::string& wanted) {
    auto find = [](const std::string& id) -> const ColorSpace* {
        if (id.rfind(kMontageNamespace, 0) == 0) return findColorSpace(id.substr(std::char_traits<char>::length(kMontageNamespace)));
        for (const auto& [mine, interop] : kInteropIds)
            if (id == interop) return findColorSpace(mine);
        for (int p = int(Primaries::Bt709); p <= int(Primaries::AdobeRgb); ++p)
            if (const char* lin = linearInteropId(Primaries(p)); lin && id == lin) return &linearColorSpace(Primaries(p));
        return nullptr;
    };
    if (const ColorSpace* c = find(wanted)) return c;
    // (the Forum's lookup: the leftmost namespace dropped, once)
    const size_t colon = wanted.find(':');
    return colon == std::string::npos ? nullptr : find(wanted.substr(colon + 1));
}

const ColorSpace& logColorSpace(Primaries p) {
    for (const auto& c : colorSpaces())
        if (c.transfer == Transfer::AcesCct && c.primaries == p) return c;
    return madeSpace(p, Transfer::AcesCct, "acescct:", "ACEScct curve");
}

OutputTransformKind outputTransformKind(const Sequence& s) {
    return s.outputTransform == "aces2" ? OutputTransformKind::Aces2 : OutputTransformKind::Filmic;
}

double displayPeakNits(const ColorSpace& to, double peakNits) {
    if (to.transfer == Transfer::Hlg) return kHlgPeak;
    return to.hdr() ? std::clamp(peakNits, 100.0, 10000.0) : 100.0;
}

namespace {

// The ACES 2.0 tone scale (its published curve, for a display of peak `n` nits): a Michaelis-Menten curve through 18 %
// grey at 10 nits on SDR (higher, a little, on brighter displays) reaching the peak at `rHit`, with a toe.
struct ToneScale {
    double peak, rHit, m2, s2, g = 1.15, t1 = 0.04;
    explicit ToneScale(double n) : peak(n) {
        constexpr double nr = 100, c = 0.18, cd = 10.013, wg = 0.14, rHitMin = 128, rHitMax = 896;
        rHit = rHitMin + (rHitMax - rHitMin) * (std::log(n / nr) / std::log(10000 / nr));
        const double m0 = n / nr, m1 = 0.5 * (m0 + std::sqrt(m0 * (m0 + 4 * t1)));
        const double u = std::pow((rHit / m1) / ((rHit / m1) + 1), g), m = m1 / u;
        const double wi = std::log(n / 100) / std::log(2.0), ct = cd / nr * (1 + wi * wg);
        const double gip = 0.5 * (ct + std::sqrt(ct * (ct + 4 * t1)));
        const double gipp2 = -(m1 * std::pow(gip / m, 1 / g)) / (std::pow(gip / m, 1 / g) - 1);
        const double w2 = c / gipp2;
        s2 = w2 * m1;
        m2 = m1 / std::pow((rHit / m1) / ((rHit / m1) + w2), g);
    }
    double nits(double x) const {
        if (!(x > 0)) return 0;
        if (x >= rHit) return peak;
        const double f = m2 * std::pow(x / (x + s2), g);
        return std::min(peak, 100 * f * f / (f + t1));
    }
    double scene(double nits) const {
        if (!(nits > 0)) return 0;
        if (nits >= peak) return rHit;
        const double h = nits / 100, f = 0.5 * (h + std::sqrt(h * (h + 4 * t1)));
        const double r = std::pow(f / m2, 1 / g);
        return r >= 1 ? rHit : std::min(rHit, s2 * r / (1 - r));
    }
};

// The ACES 2.0 config's display and view for a space (nearest peak for PQ), false where it has none.
bool aces2View(const ColorSpace& space, double peakNits, std::string& display, std::string& view) {
    const ColorSpace& to = withToneMapping(space, ToneMapping::Montage);  // (a scene-referred grade has its own transform)
    auto hdr = [&](const char* gamut, std::initializer_list<int> peaks) {
        int best = *peaks.begin();
        for (int p : peaks)
            if (std::fabs(std::log(p / peakNits)) < std::fabs(std::log(best / peakNits))) best = p;
        view = "ACES 2.0 - HDR " + std::to_string(best) + " nits (" + gamut + ")";
    };
    if (to.id == "rec709") display = "Rec.1886 Rec.709 - Display", view = "ACES 2.0 - SDR 100 nits (Rec.709)";
    else if (to.id == "srgb") display = "sRGB - Display", view = "ACES 2.0 - SDR 100 nits (Rec.709)";
    else if (to.id == "p3d65") display = "Display P3 - Display", view = "ACES 2.0 - SDR 100 nits (P3 D65)";
    else if (to.id == "rec2100pq") display = "Rec.2100-PQ - Display", hdr("Rec.2020", {500, 1000, 2000, 4000});
    else if (to.id == "p3d65pq") display = "ST2084-P3-D65 - Display", hdr("P3 D65", {108, 500, 1000, 2000, 4000});
    else if (to.id == "rec2100hlg") display = "Rec.2100-HLG - Display", view = "ACES 2.0 - HDR 1000 nits (P3 D65)";
    else return false;
    return true;
}

// A colour from one space's code values to another's exactly: linear light through the first's curve, its primaries
// into the second's, out through the second's curve.
void exactly(const double m[9], Transfer a, Transfer b, float v[3]) {
    double l[3], o[3], c[3];
    decode3(a, v, l);
    for (int i = 0; i < 3; ++i) o[i] = m[i * 3] * l[0] + m[i * 3 + 1] * l[1] + m[i * 3 + 2] * l[2];
    encode3(b, o, c);
    for (int i = 0; i < 3; ++i) v[i] = float(c[i]);
}

// Scene light in `from` (code values) to a display through the filmic transform.
void filmicPixel(float rgb[3], const ColorSpace& from, const ColorSpace& to, const ToneScale& ts, const double m[9]) {
    double c[3], l[3];
    decode3(from.transfer, rgb, c);
    const double unit = to.hdr() ? kSdrWhiteNits : 100;
    for (int r = 0; r < 3; ++r) l[r] = ts.nits(m[r * 3] * c[0] + m[r * 3 + 1] * c[1] + m[r * 3 + 2] * c[2]) / unit;
    encodeDisplayLight(to, l, rgb);
}

// Pixels as ACES2065-1 through ACES 2.0 (`count` of them, packed RGB), from code values in `from`; left as they were
// when OpenColorIO cannot.
bool aces2Pixels(float* rgb, size_t count, const ColorSpace& from, const std::string& display, const std::string& view) {
    double m[9];
    primariesMatrix(from.primaries, Primaries::Ap0, m);
    std::vector<float> v(rgb, rgb + 3 * count);
    for (size_t i = 0; i < count; ++i) exactly(m, from.transfer, Transfer::Linear, v.data() + 3 * i);
    if (!applyAces2Output(display, view, v.data(), count)) return false;
    std::copy(v.begin(), v.end(), rgb);
    return true;
}

struct OutputSetup {
    OutputTransformKind kind;
    std::string display, view;  // (ACES 2.0)
    double peak;
};
OutputSetup outputSetup(const ColorSpace& to, double peakNits, OutputTransformKind kind) {
    OutputSetup s{kind, {}, {}, displayPeakNits(to, peakNits)};
    if (kind == OutputTransformKind::Aces2 && !(aces2OutputAvailable() && aces2View(to, s.peak, s.display, s.view)))
        s.kind = OutputTransformKind::Filmic;
    return s;
}

}  // namespace

bool aces2Renders(const ColorSpace& to) {
    std::string d, v;
    return aces2OutputAvailable() && aces2View(to, 1000, d, v);
}

double filmicNits(double scene, double peakNits) { return ToneScale(peakNits).nits(scene); }
double filmicScene(double nits, double peakNits) { return ToneScale(peakNits).scene(nits); }

void outputPixel(float rgb[3], const ColorSpace& from, const ColorSpace& to, double peakNits, OutputTransformKind kind) {
    double m[9];
    if (to.sceneReferred) {
        primariesMatrix(from.primaries, to.primaries, m);
        exactly(m, from.transfer, to.transfer, rgb);
        return;
    }
    const OutputSetup s = outputSetup(to, peakNits, kind);
    if (s.kind == OutputTransformKind::Aces2 && aces2Pixels(rgb, 1, from, s.display, s.view)) return;
    primariesMatrix(from.primaries, to.primaries, m);
    filmicPixel(rgb, from, to, ToneScale(s.peak), m);
}

namespace {
// A display's code values back through the filmic transform into scene light in `to` (`m` from the display's primaries
// to `to`'s).
void filmicInverse(float rgb[3], const ColorSpace& from, const ColorSpace& to, const ToneScale& ts, const double m[9]) {
    double l[3], c[3];
    displayLight(from, rgb, l);
    const double unit = from.hdr() ? kSdrWhiteNits : 100;
    for (int i = 0; i < 3; ++i) l[i] = ts.scene(std::max(0.0, l[i]) * unit);
    for (int r = 0; r < 3; ++r) c[r] = m[r * 3] * l[0] + m[r * 3 + 1] * l[1] + m[r * 3 + 2] * l[2];
    double e[3];
    encode3(to.transfer, c, e);
    for (int i = 0; i < 3; ++i) rgb[i] = float(e[i]);
}

// Display code values (`count`, packed RGB) back through ACES 2.0 into scene light in `to`; false (left as they were)
// when OpenColorIO cannot.
bool aces2Inverse(float* rgb, size_t count, const ColorSpace& to, const std::string& display, const std::string& view) {
    std::vector<float> v(rgb, rgb + 3 * count);
    for (float& x : v) x = std::clamp(std::isfinite(x) ? x : 0.0f, 0.0f, 1.0f);
    if (!applyAces2Output(display, view, v.data(), count, true)) return false;
    double m[9];
    primariesMatrix(Primaries::Ap0, to.primaries, m);
    for (size_t i = 0; i < count; ++i) exactly(m, Transfer::Linear, to.transfer, v.data() + 3 * i);
    std::copy(v.begin(), v.end(), rgb);
    return true;
}
}  // namespace

void inverseOutputPixel(float rgb[3], const ColorSpace& from, const ColorSpace& to, double peakNits, OutputTransformKind kind) {
    const OutputSetup s = outputSetup(from, peakNits, kind);
    if (s.kind == OutputTransformKind::Aces2 && aces2Inverse(rgb, 1, to, s.display, s.view)) return;
    double m[9];
    primariesMatrix(from.primaries, to.primaries, m);
    filmicInverse(rgb, from, to, ToneScale(s.peak), m);
}

namespace {
thread_local const SceneGrading* tSceneGrading = nullptr;
}
const SceneGrading* currentSceneGrading() { return tSceneGrading; }
SceneGradingScope::SceneGradingScope(const SceneGrading* g) : previous_(tSceneGrading) { tSceneGrading = g; }
SceneGradingScope::~SceneGradingScope() { tSceneGrading = previous_; }

void convertExactly(Image& img, const ColorSpace& from, const ColorSpace& to) {
    if (img.empty() || from.id == to.id) return;
    double m[9];
    primariesMatrix(from.primaries, to.primaries, m);
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            for (int x = 0; x < img.width; ++x, p += 4) {
                const float a = p[3];
                if (a <= 0) continue;
                float c[3] = {p[0] / a, p[1] / a, p[2] / a};
                exactly(m, from.transfer, to.transfer, c);
                p[0] = c[0] * a, p[1] = c[1] * a, p[2] = c[2] * a;
            }
        }
    });
}

namespace {
// The output transform as a table on ACEScct code values of the light in `from`'s primaries (0..1 holds -0.007 to 222),
// built once per transform: 65^3, or 97^3 for ACES 2.0, whose gamut mapping bends saturated colours more sharply.
std::shared_ptr<const Lut3D> outputTable(const ColorSpace& from, const ColorSpace& to, const OutputSetup& s) {
    static std::mutex mu;
    static std::map<std::string, std::shared_ptr<const Lut3D>> cache;
    const std::string key = std::to_string(int(s.kind)) + '|' + from.id + '|' + to.id + '|' + std::to_string(std::lround(s.peak));
    {
        std::lock_guard lock(mu);
        if (auto it = cache.find(key); it != cache.end()) return it->second;
    }
    const ColorSpace& shaper = logColorSpace(from.primaries);
    auto l = std::make_shared<Lut3D>();
    const int n = s.kind == OutputTransformKind::Aces2 ? 97 : 65;
    l->size = n;
    l->data.resize(size_t(n) * n * n * 3);
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r) {
                float* d = &l->data[(size_t(b) * n * n + size_t(g) * n + size_t(r)) * 3];
                d[0] = float(r) / (n - 1), d[1] = float(g) / (n - 1), d[2] = float(b) / (n - 1);
            }
    bool done = false;
    if (s.kind == OutputTransformKind::Aces2) done = aces2Pixels(l->data.data(), size_t(n) * n * n, shaper, s.display, s.view);
    if (!done) {
        double m[9];
        primariesMatrix(shaper.primaries, to.primaries, m);
        const ToneScale ts(s.peak);
        parallelRows(n, [&](int b0, int b1) {
            for (size_t i = size_t(b0) * n * n; i < size_t(b1) * n * n; ++i) filmicPixel(&l->data[i * 3], shaper, to, ts, m);
        });
    }
    std::lock_guard lock(mu);
    return cache.emplace(key, std::move(l)).first->second;
}
}  // namespace

void outputTransform(Image& img, const ColorSpace& from, const ColorSpace& to, double peakNits, OutputTransformKind kind, bool exact) {
    if (img.empty()) return;
    if (to.sceneReferred) {
        convertExactly(img, from, to);
        return;
    }
    const OutputSetup s = outputSetup(to, peakNits, kind);
    const std::shared_ptr<const Lut3D> lut = exact ? nullptr : outputTable(from, to, s);
    const ToneScale ts(s.peak);
    double m[9];
    primariesMatrix(from.primaries, to.primaries, m);
    const bool linear = from.transfer == Transfer::Linear;
    parallelRows(img.height, [&](int y0, int y1) {
        std::vector<float> row;  // (ACES 2.0 done a row at a time)
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            if (s.kind == OutputTransformKind::Aces2 && !lut) {
                row.assign(size_t(img.width) * 3, 0.0f);
                for (int x = 0; x < img.width; ++x)
                    if (const float a = p[x * 4 + 3]; a > 0)
                        for (int k = 0; k < 3; ++k) row[size_t(x) * 3 + k] = std::isfinite(p[x * 4 + k]) ? p[x * 4 + k] / a : 0.0f;
                if (aces2Pixels(row.data(), size_t(img.width), from, s.display, s.view)) {
                    for (int x = 0; x < img.width; ++x)
                        if (const float a = p[x * 4 + 3]; a > 0)
                            for (int k = 0; k < 3; ++k) p[x * 4 + k] = row[size_t(x) * 3 + k] * a;
                    continue;
                }
            }
            for (int x = 0; x < img.width; ++x, p += 4) {
                const float a = p[3];
                if (a <= 0) continue;
                float c[3] = {p[0] / a, p[1] / a, p[2] / a};
                for (float& v : c) v = std::isfinite(v) ? v : 0.0f;
                bool inTable = false;
                if (lut) {
                    float sh[3];
                    for (int k = 0; k < 3; ++k) sh[k] = float(linearToAcescct(linear ? c[k] : toLinear(from.transfer, c[k])));
                    inTable = sh[0] >= 0 && sh[0] <= 1 && sh[1] >= 0 && sh[1] <= 1 && sh[2] >= 0 && sh[2] <= 1;
                    if (inTable) {
                        lut->apply(sh[0], sh[1], sh[2]);
                        c[0] = sh[0], c[1] = sh[1], c[2] = sh[2];
                    }
                }
                if (!inTable) {
                    // (past the table: worked out exactly; ACES 2.0 a pixel at a time)
                    if (s.kind != OutputTransformKind::Aces2 || !aces2Pixels(c, 1, from, s.display, s.view)) {  // (failing: filmic)
                        filmicPixel(c, from, to, ts, m);
                    }
                }
                p[0] = c[0] * a, p[1] = c[1] * a, p[2] = c[2] * a;
            }
        }
    });
}

void inverseOutputTransform(Image& img, const ColorSpace& from, const ColorSpace& to, double peakNits, OutputTransformKind kind) {
    if (img.empty()) return;
    if (from.sceneReferred) {
        convertExactly(img, from, to);
        return;
    }
    const OutputSetup s = outputSetup(from, peakNits, kind);
    const ToneScale ts(s.peak);
    double m[9];
    primariesMatrix(from.primaries, to.primaries, m);
    parallelRows(img.height, [&](int y0, int y1) {
        std::vector<float> row;  // (ACES 2.0 a row at a time)
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            if (s.kind == OutputTransformKind::Aces2) {
                row.assign(size_t(img.width) * 3, 0.0f);
                for (int x = 0; x < img.width; ++x)
                    if (const float a = p[x * 4 + 3]; a > 0)
                        for (int k = 0; k < 3; ++k) row[size_t(x) * 3 + k] = p[x * 4 + k] / a;
                if (aces2Inverse(row.data(), size_t(img.width), to, s.display, s.view)) {
                    for (int x = 0; x < img.width; ++x)
                        if (const float a = p[x * 4 + 3]; a > 0)
                            for (int k = 0; k < 3; ++k) p[x * 4 + k] = row[size_t(x) * 3 + k] * a;
                    continue;
                }
            }
            for (int x = 0; x < img.width; ++x, p += 4) {
                const float a = p[3];
                if (a <= 0) continue;
                float c[3] = {p[0] / a, p[1] / a, p[2] / a};
                for (float& v : c) v = std::isfinite(v) ? v : 0.0f;
                filmicInverse(c, from, to, ts, m);
                p[0] = c[0] * a, p[1] = c[1] * a, p[2] = c[2] * a;
            }
        }
    });
}

double toLinear(Transfer t, double v) {
    switch (t) {
        case Transfer::Bt1886: return std::pow(std::max(v, 0.0), 2.4);
        case Transfer::Srgb: return srgbToLinear(std::max(v, 0.0));
        case Transfer::Linear: return v;
        case Transfer::Pq: return pqToNits(v) / kSdrWhiteNits;
        case Transfer::Hlg: return hlgInverseOetf(v);  // scene light; convertPixel applies the OOTF
        case Transfer::SLog3: return slog3ToLinear(v);
        case Transfer::LogC3: return logc3ToLinear(v);
        case Transfer::LogC4: return logc4ToLinear(v);
        case Transfer::VLog: return vlogToLinear(v);
        case Transfer::CLog3: return clog3ToLinear(v);
        case Transfer::AcesCct: return acescctToLinear(v);
        case Transfer::AppleLog: return appleLogToLinear(v);
        case Transfer::DLog: return dlogToLinear(v);
        case Transfer::FLog2: return flog2ToLinear(v);
        case Transfer::NLog: return nlogToLinear(v);
        case Transfer::Log3G10: return log3g10ToLinear(v);
        case Transfer::BmdFilmGen5: return bmdGen5ToLinear(v);
        case Transfer::DavinciIntermediate: return davinciIntermediateToLinear(v);
        case Transfer::GoProLog: return goProToLinear(v, 400);
        case Transfer::GoProLog2: return goProToLinear(v, 600);
        case Transfer::LLog: return llogToLinear(v);
        case Transfer::CLog2: return clog2ToLinear(v);
        case Transfer::Gamma22: return std::pow(std::max(v, 0.0), kAdobeGamma);
        case Transfer::Adx10:
        case Transfer::Adx16: return adxToLinear(t, v);
        case Transfer::SLog2: return slog2ToLinear(v);
        case Transfer::FLog: return flogToLinear(v);
        case Transfer::ILog: return ilogToLinear(v);
    }
    return v;
}

double fromLinear(Transfer t, double l) {
    switch (t) {
        case Transfer::Bt1886: return std::pow(std::max(l, 0.0), 1 / 2.4);
        case Transfer::Srgb: return linearToSrgb(std::max(l, 0.0));
        case Transfer::Linear: return l;
        case Transfer::Pq: return nitsToPq(l * kSdrWhiteNits);
        case Transfer::Hlg: return hlgOetf(l);
        case Transfer::SLog3: return linearToSlog3(l);
        case Transfer::LogC3: return linearToLogc3(l);
        case Transfer::LogC4: return linearToLogc4(l);
        case Transfer::VLog: return linearToVlog(l);
        case Transfer::CLog3: return linearToClog3(l);
        case Transfer::AcesCct: return linearToAcescct(l);
        case Transfer::AppleLog: return linearToAppleLog(l);
        case Transfer::DLog: return linearToDlog(l);
        case Transfer::FLog2: return linearToFlog2(l);
        case Transfer::NLog: return linearToNlog(l);
        case Transfer::Log3G10: return linearToLog3g10(l);
        case Transfer::BmdFilmGen5: return linearToBmdGen5(l);
        case Transfer::DavinciIntermediate: return linearToDavinciIntermediate(l);
        case Transfer::GoProLog: return linearToGoPro(l, 400);
        case Transfer::GoProLog2: return linearToGoPro(l, 600);
        case Transfer::LLog: return linearToLlog(l);
        case Transfer::CLog2: return linearToClog2(l);
        case Transfer::Gamma22: return std::pow(std::max(l, 0.0), 1 / kAdobeGamma);
        case Transfer::Adx10:
        case Transfer::Adx16: return linearToAdx(t, l);
        case Transfer::SLog2: return linearToSlog2(l);
        case Transfer::FLog: return linearToFlog(l);
        case Transfer::ILog: return linearToIlog(l);
    }
    return l;
}

void primariesMatrix(Primaries from, Primaries to, double m[9]) {
    double a[9], b[9], bInv[9];
    primariesToXyz(from, a);
    primariesToXyz(to, b);
    invert3(b, bInv);
    mul3(bInv, a, m);
}

namespace {
// ---- Report ITU-R BT.2446-1: methods A and C, on BT.2020 display light in cd/m² ----
// Method A (§ 4): HDR made at 1000 cd/m² into SDR at 100 (Tables 2 and 3), and SDR into HDR (Table 4).
void bt2446aDown(const double nits[3], double sdr[3]) {
    double p[3];
    for (int i = 0; i < 3; ++i) p[i] = std::pow(std::clamp(nits[i] / 1000, 0.0, 1.0), 1 / 2.4);
    const double y = luminance2020(p[0], p[1], p[2]);
    const double rhoHdr = 1 + 32 * std::pow(1000.0 / 10000, 1 / 2.4), rhoSdr = 1 + 32 * std::pow(100.0 / 10000, 1 / 2.4);
    const double yp = std::log(1 + (rhoHdr - 1) * y) / std::log(rhoHdr);
    const double yc = yp <= 0.7399 ? 1.0770 * yp : yp < 0.9909 ? -1.1510 * yp * yp + 2.7811 * yp - 0.6302 : 0.5 * yp + 0.5;
    const double ySdr = (std::pow(rhoSdr, yc) - 1) / (rhoSdr - 1);
    const double f = y > 0 ? ySdr / (1.1 * y) : 0;
    const double cb = f * (p[2] - y) / 1.8814, cr = f * (p[0] - y) / 1.4746;
    const double yt = ySdr - std::max(0.1 * cr, 0.0);
    const double out[3] = {yt + 1.4746 * cr, yt - 0.16455 * cb - 0.57135 * cr, yt + 1.8814 * cb};
    for (int i = 0; i < 3; ++i) sdr[i] = std::pow(std::clamp(out[i], 0.0, 1.0), 2.4) * 100;
}
void bt2446aUp(const double sdr[3], double nits[3]) {
    double p[3];
    for (int i = 0; i < 3; ++i) p[i] = std::pow(std::clamp(sdr[i] / 100, 0.0, 1.0), 1 / 2.4);
    const double y = luminance2020(p[0], p[1], p[2]);
    const double cb = (p[2] - y) / 1.8814, cr = (p[0] - y) / 1.4746;
    const double y2 = 255.0 * y;
    const double e = y2 <= 70 ? 1.8712e-5 * y2 * y2 - 2.7334e-3 * y2 + 1.3141 : 2.8305e-6 * y2 * y2 - 7.4622e-4 * y2 + 1.2528;
    const double yHdr = y2 > 0 ? std::pow(y2, e) : 0;
    const double sc = y > 0 ? 1.075 * yHdr / y : 1;
    const double cbH = cb * sc, crH = cr * sc;
    const double out[3] = {yHdr + 1.4746 * crH, yHdr - 0.16455 * cbH - 0.57135 * crH, yHdr + 1.8814 * cbH};
    for (int i = 0; i < 3; ++i) nits[i] = std::pow(std::clamp(out[i], 0.0, 1000.0) / 1000, 2.4) * 1000;
}
// Method C (§ 6): HDR into SDR (§§ 6.1.1 to 6.1.7, without the optional § 6.1.8) and its exact inverse (§ 6.2), with
// k1 and k3 of equation (10) and a light crosstalk (α = 0.05; the report leaves it between 0 and 0.33). k2 and k4 are
// worked out from them by equations (7) and (8), as rounded in (10) the two parts of the curve miss each other by
// 0.035 cd/m², and its inverse would turn back on itself there.
constexpr double kK1 = 0.83802, kK3 = 0.74204, kAlpha = 0.05;
constexpr double kKnee = 58.5 / kK1;  // the inflection point, cd/m² of HDR
const double kK2 = kK1 * (1 - kK3) * kKnee, kK4 = kK1 * kKnee - kK2 * std::log(1 - kK3);
// (the light Method C brings down to SDR's 100 cd/m²)
const double kCWhite = kKnee * (std::exp((100 - kK4) / kK2) + kK3);
void bt2446c(const double in[3], double out[3], bool down) {
    static const double toXyz[9] = {0.6370, 0.1446, 0.1689, 0.2627, 0.6780, 0.0593, 0.0000, 0.0281, 1.0610};
    static const double cross[9] = {1 - 2 * kAlpha, kAlpha, kAlpha, kAlpha, 1 - 2 * kAlpha, kAlpha, kAlpha, kAlpha, 1 - 2 * kAlpha};
    static const auto inverses = [] {
        std::array<double, 18> m{};
        invert3(toXyz, m.data());
        invert3(cross, m.data() + 9);
        return m;
    }();
    const double* fromXyz = inverses.data();
    const double* uncross = inverses.data() + 9;
    auto apply = [](const double* m, const double v[3], double r[3]) {
        for (int i = 0; i < 3; ++i) r[i] = m[i * 3] * v[0] + m[i * 3 + 1] * v[1] + m[i * 3 + 2] * v[2];
    };
    double x[3], xyz[3];
    apply(cross, in, x);
    apply(toXyz, x, xyz);
    const double sum = xyz[0] + xyz[1] + xyz[2];
    if (!(sum > 1e-12) || !(xyz[1] > 1e-12)) {
        out[0] = out[1] = out[2] = 0;
        return;
    }
    const double cx = xyz[0] / sum, cy = xyz[1] / sum, y = xyz[1];
    const double mapped = down ? (y < kKnee ? kK1 * y : kK2 * std::log(y / kKnee - kK3) + kK4)
                               : (y < kK1 * kKnee ? y / kK1 : kKnee * (std::exp((y - kK4) / kK2) + kK3));
    const double back[3] = {cx / cy * mapped, mapped, (1 - cx - cy) / cy * mapped};
    apply(fromXyz, back, x);
    apply(uncross, x, out);
}

// A pixel between SDR and HDR by `t` (one of the BT.2446 methods): code values in `from` to code values in `to`.
// `hdrPeakNits`: the HDR side's peak (a PQ source's master; HLG's is 1000).
void convertBt2446(float rgb[3], const ColorSpace& from, const ColorSpace& to, double hdrPeakNits, ToneMapping t) {
    double c[3], in[3], out[3], m[9];
    displayLight(from, rgb, c);  // (relative to SDR white, or HDR reference white)
    primariesMatrix(from.primaries, Primaries::Bt2020, m);
    const double scale = from.hdr() ? kSdrWhiteNits : 100;
    for (int r = 0; r < 3; ++r) in[r] = std::max(0.0, (m[r * 3] * c[0] + m[r * 3 + 1] * c[1] + m[r * 3 + 2] * c[2]) * scale);
    if (from.hdr()) {
        // A master brighter than the method takes (A: 1000 cd/m²; C: what it brings to SDR white) is rolled off to
        // it first, as BT.2390's EETF does on the brightest channel (all three scaled alike), rather than clipped.
        const double peak = from.transfer == Transfer::Hlg ? kHlgPeak : std::clamp(hdrPeakNits, 100.0, 10000.0);
        const double top = toneMappingWhiteNits(t), mx = std::max({in[0], in[1], in[2]});
        if (peak > top && mx > 0) {
            const double pqPeak = nitsToPq(peak), e = std::min(nitsToPq(mx) / pqPeak, 1.0);
            const double rolled = std::min(pqToNits(bt2390Eetf(e, nitsToPq(top) / pqPeak) * pqPeak), top);
            for (double& v : in) v *= rolled / mx;
        }
        if (t == ToneMapping::Bt2446A) bt2446aDown(in, out);
        else bt2446c(in, out, true);
    } else {
        for (double& v : in) v = std::min(v, 100.0);  // (SDR's own range: its peak at 100 cd/m²)
        if (t == ToneMapping::Bt2446A) bt2446aUp(in, out);
        else bt2446c(in, out, false);
    }
    // Into the target's primaries, relative again, held to what its display shows.
    primariesMatrix(Primaries::Bt2020, to.primaries, m);
    const double toScale = to.hdr() ? kSdrWhiteNits : 100;
    const double most = to.hdr() ? (to.transfer == Transfer::Hlg ? kHlgPeak : hdrPeakNits) / kSdrWhiteNits : 1.0;
    double l[3];
    for (int r = 0; r < 3; ++r)
        l[r] = std::clamp((m[r * 3] * out[0] + m[r * 3 + 1] * out[1] + m[r * 3 + 2] * out[2]) / toScale, 0.0, most);
    encodeDisplayLight(to, l, rgb);
}

// The tone mapping a conversion takes: the SDR side's, between an SDR display space and an HDR one.
ToneMapping conversionToneMapping(const ColorSpace& from, const ColorSpace& to) {
    if (!from.hdr() && !from.sceneReferred && to.hdr()) return from.toneMapping;
    if (from.hdr() && !to.hdr() && !to.sceneReferred) return to.toneMapping;
    return ToneMapping::Montage;
}

// convertPixel with the primaries matrix already worked out.
void convertPixelWith(float rgb[3], const ColorSpace& from, const ColorSpace& to, double hdrPeakNits, const double m[9]) {
    if (const ToneMapping t = conversionToneMapping(from, to); t != ToneMapping::Montage) {
        convertBt2446(rgb, from, to, hdrPeakNits, t);
        return;
    }
    // 1. Code values to linear light in the source primaries.
    double c[3];
    displayLight(from, rgb, c);
    // 2. Into the target primaries.
    double l[3];
    for (int r = 0; r < 3; ++r) l[r] = m[r * 3] * c[0] + m[r * 3 + 1] * c[1] + m[r * 3 + 2] * c[2];
    const bool targetDisplay = !to.sceneReferred;
    if (targetDisplay) {
        for (double& v : l) v = std::max(v, 0.0);
        const double peakRel = (to.hdr() ? (to.transfer == Transfer::Hlg ? kHlgPeak : hdrPeakNits) : kSdrWhiteNits) / kSdrWhiteNits;
        if (from.sceneReferred) {
            // Display rendering for camera footage: 18 % grey to ~26 % of white
            // (SDR) or 26 nits (HDR), with a filmic shoulder up to the peak.
            for (double& v : l) {
                if (!to.hdr()) {
                    const double x = v * 0.6;
                    v = std::clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
                } else {
                    const double x = v * (26.0 / kSdrWhiteNits) / 0.18;
                    v = x / (1 + x / peakRel);
                }
            }
        } else if (from.hdr() && !to.hdr()) {
            // HDR into SDR: roll the brightest channel off above 75 % of SDR
            // white, scaling all three so hue and saturation are kept.
            const double mx = std::max({l[0], l[1], l[2]});
            constexpr double knee = 0.75;
            if (mx > knee) {
                const double out = knee + (1 - knee) * (1 - std::exp(-(mx - knee) / (1 - knee)));
                for (double& v : l) v *= out / mx;
            }
        }
        for (double& v : l) v = std::min(v, peakRel);
    }
    if (targetDisplay) {
        encodeDisplayLight(to, l, rgb);
        return;
    }
    double e[3];
    encode3(to.transfer, l, e);
    for (int i = 0; i < 3; ++i) rgb[i] = float(e[i]);
}
}  // namespace

double toneMappingWhiteNits(ToneMapping t) { return t == ToneMapping::Bt2446A ? 1000.0 : t == ToneMapping::Bt2446C ? kCWhite : 0.0; }

void displayLight(const ColorSpace& space, const float rgb[3], double c[3]) {
    decode3(space.transfer, rgb, c);
    if (space.transfer == Transfer::Hlg) {
        // HLG OOTF (1000-nit display, system gamma 1.2): scene light to display light.
        const double ys = std::max(0.0, luminance2020(c[0], c[1], c[2]));
        const double k = kHlgPeak * std::pow(ys, kHlgGamma - 1) / kSdrWhiteNits;
        for (int i = 0; i < 3; ++i) c[i] *= k;
    }
}

void encodeDisplayLight(const ColorSpace& space, const double light[3], float rgb[3]) {
    double l[3] = {light[0], light[1], light[2]};
    if (space.transfer == Transfer::Hlg) {
        // Inverse OOTF: display light back to scene light.
        const double yd = std::max(1e-12, luminance2020(l[0], l[1], l[2]) * kSdrWhiteNits / kHlgPeak);
        const double k = std::pow(yd, (1 - kHlgGamma) / kHlgGamma) * kSdrWhiteNits / kHlgPeak;
        for (double& v : l) v *= k;
    }
    for (int i = 0; i < 3; ++i) rgb[i] = float(std::clamp(fromLinear(space.transfer, l[i]), 0.0, 1.0));
}

void chromaticitiesToXyz(const double xy[8], double m[9]) {
    const Chroma c{xy[0], xy[1], xy[2], xy[3], xy[4], xy[5], xy[6], xy[7]};
    double toXyz[9];
    rgbToXyz(c, toXyz);
    double adapt[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (std::fabs(c.wx - 0.3127) > 1e-6 || std::fabs(c.wy - 0.3290) > 1e-6) bradford(c.wx, c.wy, 0.3127, 0.3290, adapt);
    mul3(adapt, toXyz, m);
}

void linearToLab(Primaries p, const double rgb[3], double lab[3]) {
    double m[9];
    primariesToXyz(p, m);
    double xyz[3];
    for (int r = 0; r < 3; ++r) xyz[r] = m[r * 3] * rgb[0] + m[r * 3 + 1] * rgb[1] + m[r * 3 + 2] * rgb[2];
    const double white[3] = {m[0] + m[1] + m[2], m[3] + m[4] + m[5], m[6] + m[7] + m[8]};
    auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
    const double fx = f(xyz[0] / white[0]), fy = f(xyz[1] / white[1]), fz = f(xyz[2] / white[2]);
    lab[0] = 116 * fy - 16;
    lab[1] = 500 * (fx - fy);
    lab[2] = 200 * (fy - fz);
}

double deltaE2000(const double a[3], const double b[3]) {
    constexpr double kPi = 3.14159265358979323846, deg = kPi / 180;
    const double c1 = std::hypot(a[1], a[2]), c2 = std::hypot(b[1], b[2]), cm = (c1 + c2) / 2;
    const double g = 0.5 * (1 - std::sqrt(std::pow(cm, 7) / (std::pow(cm, 7) + std::pow(25.0, 7))));
    const double a1 = a[1] * (1 + g), a2 = b[1] * (1 + g);
    const double cp1 = std::hypot(a1, a[2]), cp2 = std::hypot(a2, b[2]);
    auto hue = [&](double x, double y) {
        if (x == 0 && y == 0) return 0.0;
        const double h = std::atan2(y, x) / deg;
        return h < 0 ? h + 360 : h;
    };
    const double h1 = hue(a1, a[2]), h2 = hue(a2, b[2]);
    const double dL = b[0] - a[0], dC = cp2 - cp1;
    double dh = 0;
    if (cp1 * cp2 != 0) {
        dh = h2 - h1;
        if (dh > 180) dh -= 360;
        else if (dh < -180) dh += 360;
    }
    const double dH = 2 * std::sqrt(cp1 * cp2) * std::sin(dh / 2 * deg);
    const double lm = (a[0] + b[0]) / 2, cpm = (cp1 + cp2) / 2;
    double hm = h1 + h2;
    if (cp1 * cp2 != 0) {
        if (std::fabs(h1 - h2) <= 180) hm = (h1 + h2) / 2;
        else hm = (h1 + h2 < 360) ? (h1 + h2 + 360) / 2 : (h1 + h2 - 360) / 2;
    }
    const double t = 1 - 0.17 * std::cos((hm - 30) * deg) + 0.24 * std::cos(2 * hm * deg) + 0.32 * std::cos((3 * hm + 6) * deg) -
                     0.20 * std::cos((4 * hm - 63) * deg);
    const double dTheta = 30 * std::exp(-std::pow((hm - 275) / 25, 2));
    const double rc = 2 * std::sqrt(std::pow(cpm, 7) / (std::pow(cpm, 7) + std::pow(25.0, 7)));
    const double sl = 1 + 0.015 * std::pow(lm - 50, 2) / std::sqrt(20 + std::pow(lm - 50, 2));
    const double sc = 1 + 0.045 * cpm, sh = 1 + 0.015 * cpm * t;
    const double rt = -std::sin(2 * dTheta * deg) * rc;
    return std::sqrt(std::pow(dL / sl, 2) + std::pow(dC / sc, 2) + std::pow(dH / sh, 2) + rt * (dC / sc) * (dH / sh));
}

void invertMatrix3(const double m[9], double out[9]) { invert3(m, out); }
void multiplyMatrix3(const double a[9], const double b[9], double out[9]) { mul3(a, b, out); }

bool primariesChromaticities(Primaries p, double xy[8]) {
    if (p == Primaries::SGamut3Venice || p == Primaries::SGamut3CineVenice) return false;
    const Chroma c = chroma(p);
    const double v[8] = {c.rx, c.ry, c.gx, c.gy, c.bx, c.by, c.wx, c.wy};
    std::copy(v, v + 8, xy);
    return true;
}

void primariesToXyz(Primaries p, double m[9]) {
    // The makers' published matrices to ACES AP0 (the ACES IDTs).
    static const double sgamut3cine[9] = {0.6387886672, 0.2723514337, 0.0888598992, -0.0039159061, 1.0880732308,
                                          -0.0841573249, -0.0299072021, -0.0264325799, 1.0563397820};
    static const double awg3[9] = {0.680206, 0.236137, 0.083658, 0.085415, 1.017471, -0.102886, 0.002057, -0.062563, 1.060506};
    static const double cinemaGamut[9] = {0.763064455, 0.149021161, 0.087914384, 0.003657457, 1.10696038,
                                          -0.110617837, -0.009407794, -0.218383305, 1.227791099};
    static const double sgamut3venice[9] = {0.7933297411, 0.0890786256, 0.1175916333, 0.0155810585, 1.0327123069,
                                            -0.0482933654, -0.0188647478, 0.0127694121, 1.0060953358};
    static const double sgamut3cinevenice[9] = {0.6742570921, 0.2205717359, 0.1051711720, -0.0093136061, 1.1059588614,
                                                -0.0966452553, -0.0382090673, -0.0179383766, 1.0561474439};
    const double* toAp0 = p == Primaries::SGamut3Cine         ? sgamut3cine
                          : p == Primaries::AlexaWideGamut3   ? awg3
                          : p == Primaries::CinemaGamut       ? cinemaGamut
                          : p == Primaries::SGamut3Venice     ? sgamut3venice
                          : p == Primaries::SGamut3CineVenice ? sgamut3cinevenice
                                                              : nullptr;
    if (toAp0) {
        double ap0[9];
        primariesToXyz(Primaries::Ap0, ap0);
        mul3(ap0, toAp0, m);
        return;
    }
    const Chroma c = chroma(p);
    double toXyz[9];
    rgbToXyz(c, toXyz);
    double adapt[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (std::fabs(c.wx - 0.3127) > 1e-6 || std::fabs(c.wy - 0.3290) > 1e-6) bradford(c.wx, c.wy, 0.3127, 0.3290, adapt);
    mul3(adapt, toXyz, m);
}

double bt2390Eetf(double e, double maxLum) {
    const double ks = std::max(0.0, 1.5 * maxLum - 0.5);
    if (e < ks) return e;
    const double t = (e - ks) / (1 - ks), t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * ks + (t3 - 2 * t2 + t) * (1 - ks) + (-2 * t3 + 3 * t2) * maxLum;
}

double codeToNits(const ColorSpace& space, double code) {
    switch (space.transfer) {
        case Transfer::Pq: return pqToNits(code);
        case Transfer::Hlg: return kHlgPeak * std::pow(hlgInverseOetf(code), kHlgGamma);  // neutral: Ys is E
        case Transfer::Bt1886:
        case Transfer::Gamma22:
        case Transfer::Srgb: return 100 * toLinear(space.transfer, std::clamp(code, 0.0, 1.0));
        default: return -1;
    }
}

double nitsToCode(const ColorSpace& space, double nits) {
    nits = std::max(0.0, nits);
    switch (space.transfer) {
        case Transfer::Pq: return nitsToPq(nits);
        case Transfer::Hlg: return hlgOetf(std::pow(std::min(nits / kHlgPeak, 1.0), 1 / kHlgGamma));
        case Transfer::Bt1886:
        case Transfer::Gamma22:
        case Transfer::Srgb: return std::clamp(fromLinear(space.transfer, nits / 100), 0.0, 1.0);
        default: return -1;
    }
}

double pixelMaxNits(const ColorSpace& space, const float rgb[3]) {
    const double mx = std::max({rgb[0], rgb[1], rgb[2]});
    if (space.transfer != Transfer::Hlg) return codeToNits(space, mx);
    // HLG: each channel's display light is the peak times the scene luminance to the gamma less one, times the channel.
    double e[3];
    for (int i = 0; i < 3; ++i) e[i] = hlgInverseOetf(rgb[i]);
    const double ys = std::max(0.0, luminance2020(e[0], e[1], e[2]));
    return kHlgPeak * std::pow(ys, kHlgGamma - 1) * std::max({e[0], e[1], e[2]});
}

void convertPixel(float rgb[3], const ColorSpace& from, const ColorSpace& to, double hdrPeakNits) {
    double m[9];
    primariesMatrix(from.primaries, to.primaries, m);
    convertPixelWith(rgb, from, to, hdrPeakNits, m);
}

std::shared_ptr<const Lut3D> conversionLut(const ColorSpace& from, const ColorSpace& to, double hdrPeakNits) {
    if (sameColorSpace(from, to)) return nullptr;
    // The whole conversion as a 65^3 LUT, built once per pair.
    static std::mutex m;
    static std::map<std::tuple<std::string, std::string, int>, std::shared_ptr<Lut3D>> cache;
    std::shared_ptr<Lut3D> lut;
    {
        std::lock_guard lock(m);
        auto& slot = cache[{from.id, to.id, int(std::lround(hdrPeakNits))}];
        if (!slot) {
            auto l = std::make_shared<Lut3D>();
            const int n = 65;
            l->size = n;
            l->data.resize(size_t(n) * n * n * 3);
            double mat[9];
            primariesMatrix(from.primaries, to.primaries, mat);
            for (int b = 0; b < n; ++b)
                for (int g = 0; g < n; ++g)
                    for (int r = 0; r < n; ++r) {
                        float px[3] = {float(r) / (n - 1), float(g) / (n - 1), float(b) / (n - 1)};
                        convertPixelWith(px, from, to, hdrPeakNits, mat);
                        float* d = &l->data[(size_t(b) * n * n + size_t(g) * n + size_t(r)) * 3];
                        d[0] = px[0], d[1] = px[1], d[2] = px[2];
                    }
            slot = l;
        }
        lut = slot;
    }
    return lut;
}

void convertColor(Image& img, const ColorSpace& from, const ColorSpace& to, double hdrPeakNits) {
    if (img.empty() || sameColorSpace(from, to)) return;
    const std::shared_ptr<const Lut3D> lut = conversionLut(from, to, hdrPeakNits);
    double mat[9];
    primariesMatrix(from.primaries, to.primaries, mat);
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            for (int x = 0; x < img.width; ++x, p += 4) {
                const float a = p[3];
                if (a <= 0) continue;
                float c[3] = {p[0] / a, p[1] / a, p[2] / a};
                if (c[0] >= 0 && c[0] <= 1 && c[1] >= 0 && c[1] <= 1 && c[2] >= 0 && c[2] <= 1) {
                    lut->apply(c[0], c[1], c[2]);
                } else {
                    // Past the table (a floating-point source's highlights, or colours outside its gamut): worked out
                    // exactly rather than clipped to it.
                    for (float& v : c) v = std::isfinite(v) ? v : 0.0f;
                    convertPixelWith(c, from, to, hdrPeakNits, mat);
                }
                p[0] = c[0] * a, p[1] = c[1] * a, p[2] = c[2] * a;
            }
        }
    });
}

}  // namespace montage
