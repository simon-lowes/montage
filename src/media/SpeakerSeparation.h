// Montage — two voices talking over each other, one track each, with Conv-TasNet (Luo and Mesgarani, 2019) as
// Asteroid builds it (code MIT), trained by Joris Cosentino on Libri2Mix's clean two-speaker mixtures (whose speech is
// LibriSpeech's, CC BY 4.0); the weights are licensed CC BY-SA 4.0 and downloaded on first use. The sound is heard as
// mono at 16 kHz (the model's rate) in 10-second chunks every 8 seconds: each chunk's two voices are matched to the
// chunk before's by how alike they are over the 2 seconds the chunks share (a model gives the voices in either
// order), then crossfaded there. The graph (src/media/convtasnet-libri2mix-16k.onnx, from
// scripts/gen-convtasnet-graph.py) reads its weights in place from the author's checkpoint. Used through StemSplitter
// (StemSeparation.h) as its speaker separation.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "StemSeparation.h"

namespace montage {

constexpr int kSpeakerRate = 16000;

const ModelPack& speakerSeparationModel();

class SpeakerSplitter {
public:
    // Loads the model (once per process) after checking its licence and checksum; null with a reason if it is
    // missing, refused or cannot run.
    static std::unique_ptr<SpeakerSplitter> create(StemSplitter::Output write, std::string* error = nullptr);
    // In place of the network (for tests): the two voices [2][length] of a chunk of mono sound that starts `start`
    // samples into the input. Works without ONNX Runtime too.
    using Separator = std::function<bool(const float* mono, int64_t length, int64_t start, float* voices)>;
    static std::unique_ptr<SpeakerSplitter> createWithSeparator(StemSplitter::Output write, Separator separate);
    ~SpeakerSplitter();
    // Interleaved stereo at kSpeakerRate; each voice is handed out as interleaved stereo (the same in both channels).
    bool push(const float* stereo, size_t frames, std::string* error = nullptr);
    bool finish(std::string* error = nullptr);
    int64_t done() const;
    void setCancel(const std::atomic<bool>* cancel);  // (StemSplitter::setCancel)

    struct Impl;

private:
    SpeakerSplitter();
    std::unique_ptr<Impl> d_;
};

}  // namespace montage
