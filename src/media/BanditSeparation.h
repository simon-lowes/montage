// Montage — dialogue, music and effects from a finished mix, with Bandit v2 (Watcharasupat, Wu and Orife, "Remastering
// Divide and Remaster", 2024; code Apache-2.0, weights CC BY-SA 4.0, trained on DnR v3's openly licensed speech, music
// and effects). The authors trained a model for English, one for many languages (DnR v3's dialogue is in more than 30)
// and one each for German, French, Spanish, Mandarin and Faroese; each is downloaded on first use. Each channel is separated alone (once, when both are the same): in 8-second chunks every 6 seconds,
// crossfaded over the 2 seconds they share, the last ending where the input does; each chunk's spectrogram (2048-point
// frames every 512 samples at 48 kHz) split into 64 bands on a musical scale (about two semitones apart), modelled by
// bidirectional GRUs across time and across the bands in turn, and given a complex mask per stem. The graph (src/media/bandit-v2-eng.onnx, from scripts/gen-bandit-graph.py) reads its weights in place from the
// authors' checkpoint, downloaded on first use; every language's checkpoint holds the same tensors at the same offsets, so
// the one graph serves them all, its external data renamed for each (onnxWithExternalData), and a checkpoint whose ZIP
// does not hold every weight where the graph reads it is refused (checkpointFitsGraph). Used through StemSplitter
// (StemSeparation.h) as its 3-stem separations.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "StemSeparation.h"

namespace montage {

constexpr int kDmeRate = 48000;

// The languages there is a model for, English first: "eng", "multi" (many languages), "deu", "fra", "spa", "cmn", "fao".
const std::vector<std::string>& dmeLanguages();
// "English", "Many languages", "German", "French", "Spanish", "Mandarin Chinese", "Faroese"; "" for another code.
std::string dmeLanguageName(const std::string& language);
// The model for a language of dmeLanguages() (English's for any other).
const ModelPack& dmeModel(const std::string& language = "eng");
// An ONNX model's bytes with every external tensor's location (the file its weights are read from) set to `location`,
// the rest unchanged; empty if `model` cannot be read as an ONNX model. `changed` counts the tensors renamed.
std::string onnxWithExternalData(const std::string& model, const std::string& location, int* changed = nullptr);
// Whether each of the graph's external tensors (its name, offset and length) is where the checkpoint, a ZIP as
// PyTorch writes it, keeps the tensor of that name: at its first element in its storage's stored entry, as the
// checkpoint's index (data.pkl) says. The one graph serves every language's checkpoint on the understanding that
// they are laid out alike; one that is not would give weights read from the wrong places, so it is refused before
// loading, with `error` saying so. Only the ZIP's directory, entry headers and index are read.
bool checkpointFitsGraph(const std::string& model, const std::string& checkpoint, std::string* error = nullptr);

class BanditSplitter {
public:
    // Loads the language's model (kept loaded while it is the last one used) after checking its licence and checksum;
    // null with a reason if it is missing, refused or cannot run.
    static std::unique_ptr<BanditSplitter> create(StemSplitter::Output write, std::string* error = nullptr,
                                                  const std::string& language = "eng");
    // In place of the network (for tests): masks [channels, stems, frames, bins, 2] for a chunk's spectrogram
    // [channels, frames, bins, 2]. Null without ONNX Runtime, as create is.
    using Masks = std::function<void(int channels, const float* spectrogram, float* masks)>;
    static std::unique_ptr<BanditSplitter> createWithMasks(StemSplitter::Output write, Masks masks);
    ~BanditSplitter();
    bool push(const float* stereo, size_t frames, std::string* error = nullptr);
    bool finish(std::string* error = nullptr);
    int64_t done() const;
    void setCancel(const std::atomic<bool>* cancel);  // (StemSplitter::setCancel)

    struct Impl;

private:
    BanditSplitter();
    std::unique_ptr<Impl> d_;
};

}  // namespace montage
