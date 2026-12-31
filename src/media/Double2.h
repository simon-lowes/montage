// Montage — two doubles worked on at once: media/Float4.h for sums that need the precision.
//
// Each lane is worked out exactly as a single double would be, so a loop written with these gives the same numbers as
// the plain one.
#pragma once

#include "media/Float4.h"

namespace montage {

using Double2 = double __attribute__((vector_size(16)));
using Long2 = int64_t __attribute__((vector_size(16)));

inline Double2 all2(double v) { return Double2{v, v}; }
inline Double2 load2(const float* p) { return Double2{p[0], p[1]}; }  // (two floats, as doubles)
inline Double2 size2(Double2 v) { return Double2(Long2(v) & Long2{INT64_MAX, INT64_MAX}); }  // (as std::fabs in each lane)

// The first lanes of `a` and `b`, their second lanes, and one's two lanes changed over.
#if defined(__has_builtin) && __has_builtin(__builtin_shufflevector)
inline Double2 firsts2(Double2 a, Double2 b) { return __builtin_shufflevector(a, b, 0, 2); }
inline Double2 seconds2(Double2 a, Double2 b) { return __builtin_shufflevector(a, b, 1, 3); }
inline Double2 swapped2(Double2 v) { return __builtin_shufflevector(v, v, 1, 0); }
#else
inline Double2 firsts2(Double2 a, Double2 b) { return __builtin_shuffle(a, b, Long2{0, 2}); }
inline Double2 seconds2(Double2 a, Double2 b) { return __builtin_shuffle(a, b, Long2{1, 3}); }
inline Double2 swapped2(Double2 v) { return __builtin_shuffle(v, Long2{1, 0}); }
#endif

}  // namespace montage
