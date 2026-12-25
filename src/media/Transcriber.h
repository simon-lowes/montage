// Montage — local speech-to-text with whisper.cpp (MIT). Runs on the CPU,
// or Metal on macOS; nothing leaves the machine.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ModelFiles.h"
#include "core/Transcript.h"

namespace montage {

struct WhisperModel {
    std::string name;  // "base.en"
    std::string label;
    int64_t bytes = 0;  // download size
    bool englishOnly = false;
    std::string sha256;
};

// The ggml whisper models Montage can download, smallest first.
const std::vector<WhisperModel>& whisperModels();
// Where downloaded models live ($MONTAGE_WHISPER_MODELS or the app data folder).
std::string whisperModelsDirectory();
// Local file for a model ("" if not downloaded). Accepts a name or a path. "base" is also found where the model manager
// and Simple mode keep it (transcriptionModel). A file of a known model shorter than the model is not it (a download a
// full disk once cut short): not downloaded, so that it is fetched again.
std::string whisperModelPath(const std::string& nameOrPath);
// Download location of a model.
std::string whisperModelUrl(const std::string& name);
// The same models as packs for the model manager: each a file of whisperModelsDirectory() pinned to one revision and
// checked by its SHA-256, fetched from Preferences' other address when one is given.
std::vector<ModelPack> whisperModelPacks();
// The speech model Simple mode transcribes with (99 languages, MIT), as a pack pinned to one revision and checked by
// its SHA-256 like the other models. $MONTAGE_TRANSCRIPTION_MODEL names another folder, $MONTAGE_TRANSCRIPTION_MODEL_URL
// a mirror.
const ModelPack& transcriptionModel();
// Where Simple mode's speech model is: the pack's file, else the same model downloaded from the Transcribe dialog
// (when its size matches); "" when neither is on this computer.
std::string transcriptionModelPath();
// The same without waiting for the Transcribe dialog's file to be checked (a model's SHA-256, best kept off the
// window's thread): until it has been, "" with `*checking` set, the check made on a thread of its own (one at a time
// for the file as it is; asked again meanwhile, it is not made again). Ask again later to learn what it found.
std::string transcriptionModelPathChecked(bool* checking);
// How many model files have been checked against their SHA-256 in this process (for tests).
int modelFileChecks();
bool transcriberAvailable();  // built with whisper.cpp

struct TranscribeOptions {
    std::string model;               // name or path
    std::string language = "auto";   // ISO 639-1 code or "auto"
    bool translate = false;          // translate to English
    int threads = 0;                 // 0 = automatic
    bool speakers = false;           // also tell the speakers apart (media/Diarizer.h)
    int speakerCount = 0;            // how many speak, 0 = find out
    std::vector<std::string> vocabulary;  // names and terms to expect (Project::vocabulary), given as a prompt
};

using TranscribeProgress = std::function<void(double fraction)>;

// Transcribes 16 kHz mono samples. Times are seconds from the first sample.
bool transcribeSamples(const std::vector<float>& mono16k, const TranscribeOptions& options, Transcript& out,
                       const TranscribeProgress& progress = {}, const std::atomic<bool>* cancel = nullptr,
                       std::string* error = nullptr);

// Decodes a media file's audio and transcribes it (media time), labelling
// speakers when asked.
bool transcribeMedia(const std::string& path, const TranscribeOptions& options, Transcript& out,
                     const TranscribeProgress& progress = {}, const std::atomic<bool>* cancel = nullptr,
                     std::string* error = nullptr);

}  // namespace montage
