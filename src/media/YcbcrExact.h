// Montage — Y′CbCr and range conversion done to the formula. Every matrix Montage reads or writes (BT.601, BT.709,
// BT.2020 non-constant luminance, SMPTE 240M, FCC) is built from its red and blue weights in closed form
// (Kg = 1 − Kr − Kb; Cb = (B′ − Y′) / (2 (1 − Kb)), Cr = (R′ − Y′) / (2 (1 − Kr))), and the levels from the range:
// limited (narrow) range Y′ = (16 + 219 E′Y) 2^(n−8), Cb and Cr = (128 + 224 E′C) 2^(n−8); full range Y′ = (2^n − 1) E′Y,
// Cb and Cr = (2^n − 1) E′C + 2^(n−1). Computed in double precision and rounded to the nearest code, so each code is
// the formula's to the bit.
//
// Where Montage converts faster today, FFmpeg's scaler does it with fixed-point coefficients (decoding below a
// render's quality, at less than half a picture's size, and every export to Y′CbCr). The exact path is a setting:
// setExactYcbcr for decoding (Preferences › Exact Y′CbCr conversion) and ExportSettings::exactYcbcr for exports.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace montage {

struct YcbcrMatrixInfo {
    const char* id;     // "bt601", "bt709", "bt2020", "smpte240m", "fcc"
    const char* label;  // "BT.601"
    double kr, kb;
};
const std::vector<YcbcrMatrixInfo>& ycbcrMatrices();
const YcbcrMatrixInfo* findYcbcrMatrix(const std::string& id);
// The closed-form weights nearest `kr` and `kb` (a decoder keeps them as floats): those of the matrix within 1e-5,
// else the values given.
void closedFormWeights(double kr, double kb, double& outKr, double& outKb);

struct YcbcrCoding {
    double kr = 0.2126, kb = 0.0722;
    bool fullRange = false;
    int bits = 10;  // 8 to 16
};
YcbcrCoding ycbcrCoding(const YcbcrMatrixInfo& m, bool fullRange, int bits);

// The levels of a coding: Y′ = yOff + yRange E′Y, C = cOff + cRange E′C.
struct YcbcrLevels {
    double yOff, yRange, cOff, cRange;
};
YcbcrLevels ycbcrLevels(const YcbcrCoding& c);
// The largest code of the coding's bit depth (2^n − 1).
inline int ycbcrTopCode(const YcbcrCoding& c) { return (1 << c.bits) - 1; }

// Y′CbCr code values (unrounded allowed) to R′G′B′, 0..1 for the codes' nominal range (not clamped).
void ycbcrToRgbExact(const YcbcrCoding& c, double y, double cb, double cr, double rgb[3]);
// R′G′B′ (0..1) to Y′CbCr code values, unrounded.
void rgbToYcbcrExact(const YcbcrCoding& c, double r, double g, double b, double ycbcr[3]);
// A code value rounded to the nearest code and held to 0..2^n − 1 (a file's codes; limited range's foot- and
// headroom kept).
int roundCode(double v, int bits);
// 0..1 to a 16-bit code, rounded and clamped (as Frame16 holds pictures).
inline uint16_t unitTo16(double v) { return uint16_t(v <= 0 ? 0 : v >= 1 ? 65535 : int(v * 65535.0 + 0.5)); }

// The setting: decoding through the exact path at every size and quality (slower: the matrix in double precision
// for every pixel, then resized), rather than FFmpeg's scaler where it is used for speed. Off by default.
void setExactYcbcr(bool on);
bool exactYcbcr();

}  // namespace montage
