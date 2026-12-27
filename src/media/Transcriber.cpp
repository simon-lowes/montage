#include "Transcriber.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#ifdef MONTAGE_WITH_WHISPER
#include <whisper.h>
#endif

#include "core/TranscriptCorrect.h"
#include "Decoder.h"
#include "Diarizer.h"
#include "ModelRest.h"
#include "core/Preferences.h"

namespace montage {

const std::vector<WhisperModel>& whisperModels() {
    static const std::vector<WhisperModel> models = {
        {"tiny.en", "Tiny (English, fastest)", 77704715, true,
         "921e4cf8686fdd993dcd081a5da5b6c365bfde1162e72b08d75ac75289920b1f"},
        {"base.en", "Base (English)", 147964211, true,
         "a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002"},
        {"small.en", "Small (English, accurate)", 487614201, true,
         "c6138d6d58ecc8322097e0f987c32f1be8bb0a18532a3f88f734d1bbf9c41e5d"},
        {"tiny", "Tiny (99 languages)", 77691713, false,
         "be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21"},
        {"base", "Base (99 languages)", 147951465, false,
         "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe"},
        {"small", "Small (99 languages)", 487601967, false,
         "1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b"},
        {"large-v3-turbo-q5_0", "Large v3 Turbo, compact (99 languages, best quality per size)", 574041195, false,
         "394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2"},
        {"large-v3-turbo", "Large v3 Turbo (99 languages, most accurate)", 1624555275, false,
         "1fc70f774d38eb169993ac391eea357ef47c88757ef72ee5943879b7e8e2bc69"},
    };
    return models;
}

std::string whisperModelsDirectory() {
    if (const QString chosen = prefs::text(QStringLiteral("models/speech")); !chosen.isEmpty()) return chosen.toStdString();
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) dir = QDir::homePath() + "/.montage";
    return (dir + "/whisper-models").toStdString();
}

std::string whisperModelPath(const std::string& nameOrPath) {
    if (QFileInfo::exists(QString::fromStdString(nameOrPath)) && QFileInfo(QString::fromStdString(nameOrPath)).isFile())
        return nameOrPath;
    const QString file = QString::fromStdString(whisperModelsDirectory()) + "/ggml-" + QString::fromStdString(nameOrPath) + ".bin";
    const auto& models = whisperModels();
    const auto known = std::find_if(models.begin(), models.end(), [&](const WhisperModel& m) { return m.name == nameOrPath; });
    if (const QFileInfo fi(file); fi.exists() && (known == models.end() || fi.size() >= known->bytes)) return file.toStdString();
    if (const ModelPack& pack = transcriptionModel(); nameOrPath == "base" && pack.installed()) return pack.path(pack.files[0]);
    return {};
}

std::string whisperModelUrl(const std::string& name) {
    // Preferences' "models/speechDownloads" ($MONTAGE_WHISPER_MODEL_URL) replaces the download folder (a mirror, or
    // file:// in tests).
    std::string base = "https://huggingface.co/ggerganov/whisper.cpp/resolve/main";
    if (const QString chosen = prefs::text(QStringLiteral("models/speechDownloads")); !chosen.isEmpty()) base = chosen.toStdString();
    if (!base.empty() && base.back() == '/') base.pop_back();
    return base + "/ggml-" + name + ".bin";
}

std::vector<ModelPack> whisperModelPacks() {
    std::vector<ModelPack> out;
    for (const WhisperModel& m : whisperModels()) {
        ModelPack p;
        p.id = "whisper-" + m.name;
        p.title = m.label + " speech model";
        p.licence = "MIT";
        p.sharedFolder = whisperModelsDirectory;
        p.mirror = [] { return prefs::text(QStringLiteral("models/speechDownloads")).toStdString(); };
        // (whisper.cpp's repository at one revision, the files the Transcribe dialog fetches)
        p.files = {{"ggml-" + m.name + ".bin",
                    "https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-" + m.name + ".bin",
                    m.sha256, m.bytes}};
        out.push_back(std::move(p));
    }
    return out;
}

const ModelPack& transcriptionModel() {
    static const ModelPack pack = [] {
        ModelPack p;
        p.id = "transcription-base";
        p.title = "speech model";
        p.licence = "MIT";
        p.directoryEnv = "MONTAGE_TRANSCRIPTION_MODEL";
        p.urlEnv = "MONTAGE_TRANSCRIPTION_MODEL_URL";
        p.files = {
            {"ggml-base.bin",
             "https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-base.bin",
             "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe", 147951465},
        };
        return p;
    }();
    return pack;
}

namespace {

std::atomic<int> gModelChecks{0};

// Whether `path` is the pack's file: checked against its SHA-256 (a file of the same size from another address is not
// trusted), once for each file as it is (its size and when it was written), not at every look. Given `pending`, the
// check is not waited for: until it has been made (on a thread of its own), false with `*pending` set. A check of the
// file as it is that is running already is waited for (or, given `pending`, left to run), not made again beside it;
// one of the file as it was before is let go, its result not kept (nightly 8 Dec: a late one replaced a newer one).
bool sameModelFile(const std::string& path, const ModelFile& f, bool* pending = nullptr) {
    // (never destroyed: a check on its own thread may still be running as Montage quits)
    static auto& lock = *new std::mutex;
    static auto& done = *new std::condition_variable;
    static auto& checked = *new std::map<std::string, std::pair<QString, bool>>;  // path -> (size:written, verified)
    static auto& checking = *new std::map<std::string, QString>;                  // path -> the stamp checked now
    if (pending) *pending = false;
    const QFileInfo fi(QString::fromStdString(path));
    if (fi.size() != f.bytes) return false;
    const QString stamp = QString::number(fi.size()) + QLatin1Char(':') + QString::number(fi.lastModified().toMSecsSinceEpoch());
    std::unique_lock l(lock);
    for (;;) {
        if (const auto it = checked.find(path); it != checked.end() && it->second.first == stamp) return it->second.second;
        const auto c = checking.find(path);
        if (c == checking.end() || c->second != stamp) break;
        if (pending) return *pending = true, false;
        done.wait(l);  // (the same check, running already)
    }
    checking[path] = stamp;
    auto check = [path, f, stamp] {
        ++gModelChecks;
        const bool ok = modelFileVerified(path, f);
        {
            std::lock_guard g(lock);
            if (const auto c = checking.find(path); c != checking.end() && c->second == stamp) {
                checked[path] = {stamp, ok};
                checking.erase(c);
            }
        }
        done.notify_all();
        return ok;
    };
    l.unlock();
    if (!pending) return check();
    *pending = true;
    std::thread(check).detach();
    return false;
}

}  // namespace

std::string transcriptionModelPath() {
    const ModelPack& pack = transcriptionModel();
    if (pack.installed()) return pack.path(pack.files[0]);
    // The same model downloaded by the Transcribe dialog, whose address can be changed in Preferences.
    const std::string other = whisperModelPath("base");
    if (!other.empty() && sameModelFile(other, pack.files[0])) return other;
    return {};
}

std::string transcriptionModelPathChecked(bool* checking) {
    *checking = false;
    const ModelPack& pack = transcriptionModel();
    if (pack.installed()) return pack.path(pack.files[0]);
    const std::string other = whisperModelPath("base");
    if (!other.empty() && sameModelFile(other, pack.files[0], checking)) return other;
    return {};
}

int modelFileChecks() { return gModelChecks.load(); }

bool transcriberAvailable() {
#ifdef MONTAGE_WITH_WHISPER
    return true;
#else
    return false;
#endif
}

#ifndef MONTAGE_WITH_WHISPER

bool transcribeSamples(const std::vector<float>&, const TranscribeOptions&, Transcript&, const TranscribeProgress&,
                       const std::atomic<bool>*, std::string* error) {
    if (error) *error = "This build of Montage has no speech recognition";
    return false;
}

#else

namespace {

// Loading a model takes a moment; keep the last one (until unused for a while: ModelRest.h).
std::mutex gModelMutex;
// (never freed as the program ends: by then what a graphics card runs it with may have ended)
std::shared_ptr<whisper_context>& gContext = *new std::shared_ptr<whisper_context>;
std::string gContextPath;
LastUse gUsed;

void quietLog(ggml_log_level, const char*, void*) {}

struct Callbacks {
    const TranscribeProgress* progress;
    const std::atomic<bool>* cancel;
};

std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\n");
    return s.substr(first, last - first + 1);
}

}  // namespace

bool transcribeSamples(const std::vector<float>& mono16k, const TranscribeOptions& options, Transcript& out,
                       const TranscribeProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    const std::string modelPath = whisperModelPath(options.model);
    if (modelPath.empty()) return fail("Speech model not found: " + options.model + " (download it first)");
    if (mono16k.size() < 1600) return fail("Not enough audio to transcribe");

    static ModelRest rest([](std::chrono::milliseconds unused) -> std::shared_ptr<void> {
        std::unique_lock lock(gModelMutex, std::try_to_lock);
        if (!lock || !gUsed.before(unused)) return nullptr;
        return std::exchange(gContext, nullptr);
    });
    std::lock_guard lock(gModelMutex);  // one transcription at a time per process
    const InUse use(gUsed);
    whisper_log_set(&quietLog, nullptr);
    if (!gContext || gContextPath != modelPath) {
        gContext.reset();  // (before the other is loaded)
        whisper_context_params cparams = whisper_context_default_params();
        cparams.use_gpu = true;
        if (whisper_context* c = whisper_init_from_file_with_params(modelPath.c_str(), cparams)) gContext.reset(c, whisper_free);
        gContextPath = gContext ? modelPath : std::string();
        if (!gContext) return fail("Could not load the speech model " + modelPath);
    }
    whisper_context* ctx = gContext.get();

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.n_threads = options.threads > 0 ? options.threads
                                           : int(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
    params.translate = options.translate;
    // English-only models cannot detect a language; asking them to guesses nonsense.
    const bool multilingual = whisper_is_multilingual(ctx) != 0;
    params.language = !multilingual ? "en" : options.language.empty() ? "auto" : options.language.c_str();
    params.detect_language = false;
    params.token_timestamps = true;
    // The terms to expect, as a glossary before the speech (whisper.cpp's initial prompt).
    const std::string prompt = vocabularyPrompt(options.vocabulary);
    if (!prompt.empty()) params.initial_prompt = prompt.c_str();
    params.print_progress = false;
    params.print_realtime = false;
    params.print_timestamps = false;
    params.print_special = false;
    Callbacks cb{&progress, cancel};
    params.progress_callback = [](whisper_context*, whisper_state*, int percent, void* user) {
        auto* c = static_cast<Callbacks*>(user);
        if (*c->progress) (*c->progress)(std::clamp(percent / 100.0, 0.0, 1.0));
    };
    params.progress_callback_user_data = &cb;
    params.abort_callback = [](void* user) {
        auto* c = static_cast<Callbacks*>(user);
        return c->cancel && c->cancel->load();
    };
    params.abort_callback_user_data = &cb;

    if (whisper_full(ctx, params, mono16k.data(), int(mono16k.size())) != 0)
        return fail(cancel && cancel->load() ? "Transcription cancelled" : "Transcription failed");
    if (cancel && cancel->load()) return fail("Transcription cancelled");

    Transcript t;
    t.model = QFileInfo(QString::fromStdString(modelPath)).completeBaseName().remove(QStringLiteral("ggml-")).toStdString();
    const int lang = multilingual ? whisper_full_lang_id(ctx) : whisper_lang_id("en");
    if (lang >= 0) t.language = options.translate ? "en" : whisper_lang_str(lang);
    const whisper_token eot = whisper_token_eot(ctx);
    const int segments = whisper_full_n_segments(ctx);
    for (int i = 0; i < segments; ++i) {
        TranscriptSegment seg;
        seg.start = double(whisper_full_get_segment_t0(ctx, i)) / 100.0;
        seg.end = double(whisper_full_get_segment_t1(ctx, i)) / 100.0;
        seg.text = trim(whisper_full_get_segment_text(ctx, i));
        const int tokens = whisper_full_n_tokens(ctx, i);
        for (int j = 0; j < tokens; ++j) {
            const whisper_token_data d = whisper_full_get_token_data(ctx, i, j);
            if (d.id >= eot) continue;  // special and timestamp tokens
            const std::string text = whisper_full_get_token_text(ctx, i, j);
            if (text.empty()) continue;
            const double t0 = std::max(seg.start, double(d.t0) / 100.0), t1 = std::max(t0, double(d.t1) / 100.0);
            // A token starting with a space begins a new word.
            if (seg.words.empty() || text.front() == ' ') {
                TranscriptWord w;
                w.text = trim(text);
                w.start = t0;
                w.end = t1;
                w.probability = d.p;
                if (!w.text.empty()) seg.words.push_back(w);
            } else {
                seg.words.back().text += text;
                seg.words.back().end = std::max(seg.words.back().end, t1);
                seg.words.back().probability = std::min(seg.words.back().probability, d.p);
            }
        }
        if (!seg.text.empty()) t.segments.push_back(std::move(seg));
    }
    out = std::move(t);
    return true;
}

#endif  // MONTAGE_WITH_WHISPER

bool transcribeMedia(const std::string& path, const TranscribeOptions& options, Transcript& out,
                     const TranscribeProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    AudioBufferPtr audio = decodeAudio(path, 16000, error, cancel);
    if (!audio || audio->samples.empty()) {
        if (error && error->empty()) *error = "The media has no audio";
        return false;
    }
    std::vector<float> mono(size_t(audio->frames()));
    for (size_t i = 0; i < mono.size(); ++i) mono[i] = 0.5f * (audio->samples[i * 2] + audio->samples[i * 2 + 1]);
    if (!options.speakers) return transcribeSamples(mono, options, out, progress, cancel, error);
    // Words first (most of the time), then who says them.
    auto part = [&](double from, double to) -> TranscribeProgress {
        if (!progress) return {};
        return [=](double f) { progress(from + (to - from) * f); };
    };
    Transcript t;
    if (!transcribeSamples(mono, options, t, part(0, 0.85), cancel, error)) return false;
    DiarizeOptions d;
    d.speakers = options.speakerCount;
    std::vector<SpeakerTurn> turns;
    if (!diarize(mono, d, turns, part(0.85, 1), cancel, error)) return false;
    applySpeakers(t, turns);
    out = std::move(t);
    return true;
}

}  // namespace montage
