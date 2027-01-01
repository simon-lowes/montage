// Montage — Simple mode's background analyses through the media-reading seam.
#include "Liveliness.h"

#include <cmath>

#include "Highlights.h"
#include "media/Loudness.h"
#include "media/MediaReader.h"
#include "media/SceneCuts.h"

namespace montage {

bool analyseSceneCuts(const MediaItem& m, std::vector<double>& cuts, const std::function<void(double)>& progress,
                      const std::atomic<bool>* cancel, std::string* error) {
    std::string err;
    cuts = detectSceneCuts(m, 0.5, progress, cancel, &err);
    if (cancel && cancel->load()) return false;
    if (cuts.empty() && err.empty()) {
        // (none found, or none could be looked for: a file that cannot be opened is not one without a cut)
        if (!reading::openPictures(m.path, &err) && err.empty()) err = "Its pictures could not be read";
    }
    if (!err.empty()) {
        if (error) *error = err;
        return false;
    }
    return true;
}

bool analyseLiveliness(const MediaItem& m, LivelinessResult& out, const std::function<void(double)>& progress,
                       const std::atomic<bool>* cancel, std::string* error) {
    // The scores render/Highlights adds, so that Best moments and Auto Highlights need not work them out
    // again; and the loudness of the whole file, for levelling. The sound is read a second at a time (a long
    // recording is never held whole) and a stop is heard within that.
    const size_t windows = size_t(std::ceil(m.duration / kHighlightStep));
    if (windows == 0) {
        if (error) *error = "The video has no length";
        return false;
    }
    if (progress) progress(0);
    bool heard = true, seen = true;
    const std::vector<double> loud = m.hasAudio ? highlightSoundScores(m.path, windows, cancel, &heard) : std::vector<double>(windows, 0.0);
    if (cancel && cancel->load()) return false;
    if (progress) progress(0.3);
    const std::vector<double> moving = highlightMotionScores(m.path, windows, cancel, &seen);
    if (cancel && cancel->load()) return false;
    // (a file that cannot be read is not lively nowhere: it could not be analysed)
    if (!heard || !seen) {
        if (error) *error = heard ? "Its pictures could not be read" : "Its sound could not be read";
        return false;
    }
    if (progress) progress(0.8);
    double lufs = 0;
    if (m.hasAudio) {
        LoudnessMeter meter(48000);
        const bool read = reading::soundStereoBlocks(m.path, 48000, 48000, [&](const std::vector<float>& s) {
            meter.add(s.data(), int64_t(s.size() / 2));
            return !(cancel && cancel->load());
        }, nullptr, cancel);
        if (cancel && cancel->load()) return false;
        if (const LoudnessResult r = meter.result(); read && r.valid) lufs = r.integrated;
    }
    out.loudness = loud;
    out.movement = moving;
    out.lufs = lufs;
    return true;
}

}  // namespace montage
