// Windowed-sinc float audio resampler for the web engine seam.
#pragma once

#include <vector>

namespace montage::web {

std::vector<float> resample(const std::vector<float>& interleaved, int channels, int from, int to);

}  // namespace montage::web
