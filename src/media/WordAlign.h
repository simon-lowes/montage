// Montage — when each of a known run of words is said in a recording: speech generated for typed words (regenerated
// words, a voiceover) gets word times read from its own sound rather than guessed from the text.
#pragma once

#include <atomic>
#include <string>
#include <vector>

#include "core/Transcript.h"

namespace montage {

struct WordAlignOptions {
    // A speech-to-text model (media/Transcriber.h, a name or path) that places the words said without a pause between
    // them; "" places those by their letters over the sound between the pauses.
    std::string model;
    std::string language = "auto";
    double minPause = 0.06;  // shorter quiet stretches are inside a word (a stop's closure)
};

// The words' times (seconds from the first sample) in mono speech at `rate`, in order, one for each word. A pause
// heard between two words is where one ends and the next starts, to within a few milliseconds; where there is none,
// the recognised words' times (with `model`) or the letters decide. Fails when nothing is heard.
bool alignWords(const std::vector<float>& mono, int rate, const std::vector<std::string>& words, std::vector<TranscriptWord>& out,
                const WordAlignOptions& options = {}, const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// The same for a media file's sound, as a transcript of one segment (model "aligned"): `text`'s words at the times
// they are said in it.
bool alignTextToFile(const std::string& path, const std::string& text, const std::string& language, Transcript& out,
                     const WordAlignOptions& options = {}, const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// ---- Building blocks (exposed for tests) ------------------------------------

// The stretches with sound (seconds), loud ones at most `floorDb` below the loudest 5 ms, quiet stretches shorter than
// `minPause` joined over.
std::vector<std::pair<double, double>> soundedStretches(const std::vector<float>& mono, int rate, double minPause = 0.06, double floorDb = 40);

}  // namespace montage
