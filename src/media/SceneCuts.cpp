// Montage — scene-cut detection through the media-reading seam.
#include "SceneCuts.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <numeric>

#include "MediaReader.h"

namespace montage {

namespace {

constexpr int kW = 64, kH = 36;  // analysis resolution
constexpr int kBins = 16;

struct Signature {
    std::vector<float> hist;   // kBins per channel (Y, Cb, Cr)
    std::vector<float> luma;   // kW * kH
};

Signature signatureOf(const Frame16& f) {
    Signature s;
    s.hist.assign(kBins * 3, 0.0f);
    s.luma.resize(size_t(f.width) * size_t(f.height));
    const float k = 1.0f / 65535.0f;
    for (int i = 0; i < f.width * f.height; ++i) {
        float r = f.code(size_t(i) * 4) * k, g = f.code(size_t(i) * 4 + 1) * k, b = f.code(size_t(i) * 4 + 2) * k;
        float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        float cb = (b - y) / 1.8556f + 0.5f, cr = (r - y) / 1.5748f + 0.5f;
        s.luma[size_t(i)] = y;
        s.hist[size_t(std::clamp(int(y * kBins), 0, kBins - 1))] += 1;
        s.hist[size_t(kBins + std::clamp(int(cb * kBins), 0, kBins - 1))] += 1;
        s.hist[size_t(2 * kBins + std::clamp(int(cr * kBins), 0, kBins - 1))] += 1;
    }
    float n = float(f.width * f.height);
    for (float& v : s.hist) v /= n;
    return s;
}

// 0 (identical) .. 1 (completely different).
double difference(const Signature& a, const Signature& b) {
    double h = 0;
    for (size_t i = 0; i < a.hist.size(); ++i) h += std::fabs(a.hist[i] - b.hist[i]);
    h /= 6.0;  // three histograms, each L1 distance <= 2
    double p = 0;
    for (size_t i = 0; i < a.luma.size(); ++i) p += std::fabs(a.luma[i] - b.luma[i]);
    p /= double(a.luma.size());
    return std::clamp(0.6 * h + 0.4 * std::min(1.0, p * 3.0), 0.0, 1.0);
}

}  // namespace

std::vector<double> detectSceneCuts(const FramesOf& media, double sensitivity, const AnalysisProgress& progress,
                                    const std::atomic<bool>* cancel, std::string* error) {
    std::vector<double> cuts;
    std::unique_ptr<reading::Pictures> pic = reading::openPictures(media.path, error);
    if (!pic) return cuts;
    if (pic->still()) return cuts;
    const double fps = media.rate(pic->fps());
    const double duration = pic->duration();
    const int64_t frames = int64_t(std::floor(duration * fps));
    sensitivity = std::clamp(sensitivity, 0.0, 1.0);
    const double absThreshold = 0.45 - 0.33 * sensitivity;  // 0.45 (strict) .. 0.12 (sensitive)
    const double minGap = 0.4;                               // seconds between cuts
    std::deque<double> recent;
    Signature prev;
    bool havePrev = false;
    double lastCut = -1e9;
    for (int64_t i = 0; i < frames; ++i) {
        if (cancel && cancel->load()) return {};
        double t = double(i) / fps;
        Frame16Ptr f = pic->frameAt(media.at(t), kW, kH);
        if (!f) break;
        Signature sig = signatureOf(*f);
        if (havePrev) {
            double d = difference(prev, sig);
            double avg = recent.empty() ? 0.0 : std::accumulate(recent.begin(), recent.end(), 0.0) / double(recent.size());
            // A cut is a spike well above the recent motion level.
            if (d > absThreshold && d > avg * 3.0 + 0.05 && t - lastCut >= minGap) {
                cuts.push_back(t);
                lastCut = t;
            }
            recent.push_back(d);
            if (recent.size() > 12) recent.pop_front();
        }
        prev = std::move(sig);
        havePrev = true;
        if (progress && (i % 15 == 0)) progress(double(i) / double(std::max<int64_t>(1, frames)));
    }
    if (progress) progress(1.0);
    return cuts;
}

}  // namespace montage
