// Montage — numbers written into files and media paths, the same in every locale: a C-library printf or atof
// follows the user's locale (Qt applications set it from the environment), so a German or French system would
// write 1,5 for 1.5 and read 0.5 as 0.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace montage {

// `v` with up to `digits` significant digits and a '.' for the decimal point, shortest form ("1.5", "24", "0.04").
std::string formatNumber(double v, int digits = 10);
// The number at the start of `text` written that way (a leading '+' allowed); `fallback` if there is none.
double parseNumber(const std::string& text, double fallback = 0);

// A number read from outside as a whole one: a file can say any number, and casting one an int64_t cannot hold is
// undefined. Its fraction is dropped, as a cast does, and it is kept within 2^53 either way (what a double counts
// exactly; two of them also add and subtract without overflowing); not a number is 0.
inline int64_t wholeNumber(double v) {
    constexpr double most = 9007199254740992.0;
    return std::isnan(v) ? 0 : int64_t(std::clamp(v, -most, most));
}
// The same to the nearest whole number (halves away from 0, as std::llround).
inline int64_t roundedNumber(double v) { return wholeNumber(std::round(v)); }
// The same as an int, kept within one.
inline int wholeInt(double v) {
    return int(std::clamp<int64_t>(wholeNumber(v), std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
}

}  // namespace montage
