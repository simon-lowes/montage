// Montage — Simple mode's background analyses (shared by native and browser builds).
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "core/Model.h"

namespace montage {

struct LivelinessResult {
    std::vector<double> loudness, movement;  // each kHighlightStep, 0..1
    double lufs = 0;                         // 0: not measured or silent
};

// What Simple mode's background analysis works out for a video: the lambda bodies of app/SimpleAnalysis.cpp, moved.
bool analyseLiveliness(const MediaItem& m, LivelinessResult& out, const std::function<void(double)>& progress,
                       const std::atomic<bool>* cancel, std::string* error);

bool analyseSceneCuts(const MediaItem& m, std::vector<double>& cuts, const std::function<void(double)>& progress,
                      const std::atomic<bool>* cancel, std::string* error);

}  // namespace montage
