#include "SpeakerSeparation.h"

#include <QFile>
#include <QString>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#ifdef MONTAGE_WITH_ONNXRUNTIME
#if __has_include(<onnxruntime_cxx_api.h>)
#include <onnxruntime_cxx_api.h>
#else
#include <onnxruntime/onnxruntime_cxx_api.h>
#endif
#include "OrtSupport.h"
#endif

// The network without its weights (src/media/convtasnet-libri2mix-16k.onnx), compiled in by CMake.
extern const unsigned char kConvTasNetGraph[];
extern const size_t kConvTasNetGraphSize;

namespace montage {

namespace {

constexpr const char* kCheckpoint = "pytorch_model.bin";  // (the name the graph's external data gives)
constexpr const char* kGraphFile = "convtasnet-libri2mix-16k.onnx";

// The chunks: 10 s every 8 s, crossfaded over the 2 s they share. The network takes 32 + 16 k samples.
constexpr int64_t kChunk = 10 * kSpeakerRate, kHop = 8 * kSpeakerRate, kFade = kChunk - kHop;
constexpr int kVoices = 2;

int64_t networkLength(int64_t n) { return n <= 32 ? 32 : 32 + (n - 32 + 15) / 16 * 16; }

}  // namespace

const ModelPack& speakerSeparationModel() {
    static const ModelPack pack = [] {
        ModelPack p;
        p.id = "convtasnet-libri2mix-16k";
        p.title = "speaker separation model";
        p.parentEnv = "MONTAGE_STEM_MODELS";
        p.urlEnv = "MONTAGE_SPEAKER_SPLIT_MODEL_URL";
        // The author's own upload, at a pinned revision. Its model card states CC BY-SA 4.0 as the licence (its notice
        // names CC BY-SA 3.0 as well; both let anyone use and pass the weights on); trained on Libri2Mix, LibriSpeech's
        // speech (CC BY 4.0).
        p.licence = "CC-BY-SA-4.0";
        p.files = {{kCheckpoint,
                    std::string("https://huggingface.co/JorisCos/ConvTasNet_Libri2Mix_sepclean_16k/resolve/"
                                "e1ef95ab7a037950f3a606b9a56760cf94701d3d/") + kCheckpoint,
                    "8d97f012f7b2f22bb79cb0d0983a7ba27a52c1796ee3f63cbf25b4d28630adce", 20394640}};
        return p;
    }();
    return pack;
}

#ifdef MONTAGE_WITH_ONNXRUNTIME

namespace {

struct Model {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "montage-speakers"};
    std::unique_ptr<OrtModel> session;
};

std::shared_ptr<Model> loadModel(std::string* error) {
    static std::mutex m;
    static auto* cached = new std::shared_ptr<Model>;  // kept for the session, never torn down
    std::lock_guard lock(m);
    if (keptReady(*cached, [](auto& k) { return std::vector{k.session.get()}; })) return *cached;
    if (!ortUsable(error)) return nullptr;
    const ModelPack& pack = speakerSeparationModel();
    if (!pack.installed()) {
        if (error) *error = "The " + pack.title + " is not downloaded";
        return nullptr;
    }
    if (!modelPackChecked(pack, error)) return nullptr;
    // The graph beside the checkpoint it names (rewritten when this Montage brings a different one).
    const QString dir = QString::fromStdString(pack.directory());
    const std::string graph = (dir + '/' + kGraphFile).toStdString();
    const QByteArray want = QByteArray::fromRawData(reinterpret_cast<const char*>(kConvTasNetGraph), qsizetype(kConvTasNetGraphSize));
    QFile file(QString::fromStdString(graph));
    if (!(file.open(QIODevice::ReadOnly) && file.readAll() == want)) {
        file.close();
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(want) != want.size()) {
            if (error) *error = "Cannot write the speaker separation model into " + dir.toStdString();
            return nullptr;
        }
    }
    file.close();
    try {
        auto model = std::make_shared<Model>();
        Ort::SessionOptions so;
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        so.SetIntraOpNumThreads(int(std::max(1u, std::thread::hardware_concurrency())));
#ifdef _WIN32
        const std::wstring path = QString::fromStdString(graph).toStdWString();
#else
        const std::string& path = graph;
#endif
        model->session = openModel(model->env, path.c_str(), so);
        *cached = model;
        return model;
    } catch (const Ort::Exception& e) {
        if (error) *error = std::string("The speaker separation model could not be loaded: ") + e.what();
        return nullptr;
    }
}

}  // namespace

#endif

struct SpeakerSplitter::Impl {
    Separator separate;
    StemSplitter::Output write;
    std::vector<float> fadeIn;
    std::vector<float> in;  // mono from inBase
    int64_t inBase = 0;
    int64_t received = 0;
    int64_t chunk = 0;      // the next chunk to separate
    std::vector<float> out[kVoices];  // each voice, mono from outBase
    int64_t outBase = 0;
    int64_t emitted = 0;
    std::vector<float> before[kVoices];  // the chunk before's voices, from beforeStart
    int64_t beforeStart = 0;
    bool stopped = false;
    const std::atomic<bool>* cancel = nullptr;
    std::string lastError;

    bool separateChunk(bool last, std::string* error);
    bool handOut(int64_t upTo);
};

SpeakerSplitter::SpeakerSplitter() : d_(std::make_unique<Impl>()) {}
SpeakerSplitter::~SpeakerSplitter() = default;

std::unique_ptr<SpeakerSplitter> SpeakerSplitter::create(StemSplitter::Output write, std::string* error) {
#ifndef MONTAGE_WITH_ONNXRUNTIME
    (void)write;
    if (error) *error = "This build of Montage has no ONNX Runtime";
    return nullptr;
#else
    auto model = loadModel(error);
    if (!model) return nullptr;
    auto s = createWithSeparator(std::move(write), {});
    Impl* d = s->d_.get();  // (the splitter's own, as long as it lives)
    d->separate = [model, d](const float* mono, int64_t length, int64_t, float* voices) -> bool {
        try {
            Ort::MemoryInfo cpu = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const int64_t shape[3] = {1, 1, length};
            Ort::Value input = Ort::Value::CreateTensor<float>(cpu, const_cast<float*>(mono), size_t(length), shape, 3);
            const char* inName = "mixture";
            const char* outName = "sources";
            // A chunk takes a second or more: a cancel stops it partway (ONNX Runtime ends the run with an error).
            Ort::RunOptions options;
            std::mutex guard;
            std::condition_variable wake;
            bool ran = false;
            std::thread watch;
            if (d->cancel)
                watch = std::thread([&] {
                    std::unique_lock lock(guard);
                    while (!ran && !d->cancel->load()) wake.wait_for(lock, std::chrono::milliseconds(50));
                    if (!ran) options.SetTerminate();
                });
            auto finished = [&] {
                if (!watch.joinable()) return;
                {
                    std::lock_guard lock(guard);
                    ran = true;
                }
                wake.notify_one();
                watch.join();
            };
            std::vector<Ort::Value> result;
            try {
                result = model->session->Run(options, &inName, &input, 1, &outName, 1);
            } catch (...) {
                finished();
                if (d->cancel && d->cancel->load()) {
                    d->lastError = "Cancelled";
                    return false;
                }
                throw;
            }
            finished();
            if (result.empty() || result[0].GetTensorTypeAndShapeInfo().GetElementCount() != size_t(kVoices * length)) {
                d->lastError = "The speaker separation model gave sound of the wrong length";
                return false;
            }
            const float* v = result[0].GetTensorData<float>();
            std::copy(v, v + kVoices * length, voices);
            return true;
        } catch (const Ort::Exception& e) {
            d->lastError = std::string("The speaker separation failed: ") + e.what();
            return false;
        }
    };
    return s;
#endif
}

std::unique_ptr<SpeakerSplitter> SpeakerSplitter::createWithSeparator(StemSplitter::Output write, Separator separate) {
    std::unique_ptr<SpeakerSplitter> s(new SpeakerSplitter());
    Impl& d = *s->d_;
    d.separate = std::move(separate);
    d.write = std::move(write);
    d.fadeIn.resize(size_t(kFade));  // (and the fade out its complement: they add up to one)
    for (int64_t i = 0; i < kFade; ++i) d.fadeIn[size_t(i)] = float(std::pow(std::sin(M_PI / 2 * (double(i) + 0.5) / double(kFade)), 2));
    return s;
}

int64_t SpeakerSplitter::done() const { return d_->emitted; }
void SpeakerSplitter::setCancel(const std::atomic<bool>* cancel) { d_->cancel = cancel; }

bool SpeakerSplitter::Impl::handOut(int64_t upTo) {
    if (upTo <= emitted) return true;
    std::vector<std::vector<float>> blocks(kVoices);
    const size_t from = size_t(emitted - outBase), to = size_t(upTo - outBase);
    for (int k = 0; k < kVoices; ++k) {
        std::vector<float>& o = out[k];
        if (o.size() < to) o.resize(to, 0.0f);
        std::vector<float>& b = blocks[size_t(k)];
        b.resize((to - from) * 2);
        for (size_t i = from; i < to; ++i) b[(i - from) * 2] = b[(i - from) * 2 + 1] = o[i];
        o.erase(o.begin(), o.begin() + std::ptrdiff_t(to));
    }
    outBase = upTo;
    emitted = upTo;
    if (!write(blocks)) stopped = true;
    return !stopped;
}

bool SpeakerSplitter::Impl::separateChunk(bool last, std::string* error) {
    if (cancel && cancel->load()) {
        if (error) *error = "Cancelled";
        return false;
    }
    // Chunk c starts at c kHop, except that the last one ends where the input does (so it is a whole chunk when the
    // input is that long); input shorter than a chunk is separated whole.
    const int64_t from = chunk * kHop;
    const int64_t start = last ? std::max<int64_t>(0, std::min<int64_t>(from, received - kChunk)) : from;
    const int64_t length = std::min<int64_t>(kChunk, received - start);
    const int64_t padded = networkLength(length);
    std::vector<float> x(size_t(padded), 0.0f);
    for (int64_t i = 0; i < length; ++i) {
        const size_t idx = size_t(start + i - inBase);
        x[size_t(i)] = idx < in.size() ? in[idx] : 0.0f;
    }
    std::vector<float> voices(size_t(kVoices * padded), 0.0f);
    lastError.clear();
    if (!separate(x.data(), padded, start, voices.data())) {
        if (error) *error = lastError.empty() ? std::string("The speaker separation failed") : lastError;
        return false;
    }
    const float* v[kVoices] = {voices.data(), voices.data() + padded};
    // The voices in the chunk before's order: whichever way round they are more alike over the stretch both chunks
    // hear (by correlation, so a voice heard louder in one chunk is still itself).
    if (chunk > 0) {
        const int64_t a = start, b = std::min(start + length, beforeStart + int64_t(before[0].size()));
        double dot[kVoices][kVoices] = {}, mine[kVoices] = {}, theirs[kVoices] = {};
        for (int64_t p = a; p < b; ++p)
            for (int i = 0; i < kVoices; ++i) {
                const double m = v[i][p - start];
                mine[i] += m * m;
                const double t = before[i][size_t(p - beforeStart)];
                theirs[i] += t * t;
                for (int j = 0; j < kVoices; ++j) dot[i][j] += m * before[j][size_t(p - beforeStart)];
            }
        auto corr = [&](int i, int j) { return dot[i][j] / std::sqrt(mine[i] * theirs[j] + 1e-20); };
        if (corr(0, 1) + corr(1, 0) > corr(0, 0) + corr(1, 1)) std::swap(v[0], v[1]);
    }
    // Each voice crossfaded with the chunks either side: faded in over the kFade from `from` (before which the chunk
    // before is heard alone), faded out over the kFade where the next chunk begins.
    auto weight = [&](int64_t p) {
        if (chunk > 0 && p < from + kFade) return p < from ? 0.0f : fadeIn[size_t(p - from)];
        if (!last && p >= from + kHop) return 1.0f - fadeIn[size_t(p - from - kHop)];
        return 1.0f;
    };
    const int64_t first = std::max(start, outBase);  // (what comes before is out already, the chunk before's alone)
    const int64_t end = start + length;
    for (int k = 0; k < kVoices; ++k) {
        std::vector<float>& o = out[k];
        if (o.size() < size_t(end - outBase)) o.resize(size_t(end - outBase), 0.0f);
        for (int64_t p = first; p < end; ++p) o[size_t(p - outBase)] += v[k][p - start] * weight(p);
        before[k].assign(v[k], v[k] + length);
    }
    beforeStart = start;
    ++chunk;
    // Input before this chunk's start is no longer needed (the last chunk may begin before the next one would, but
    // never before this one: it is only separated once the input runs a chunk past here); output before the next
    // chunk is complete (up to the input's end).
    if (from > inBase) {
        const size_t drop = std::min(in.size(), size_t(from - inBase));
        in.erase(in.begin(), in.begin() + std::ptrdiff_t(drop));
        inBase = from;
    }
    return handOut(last ? end : std::min<int64_t>(chunk * kHop, received));
}

bool SpeakerSplitter::push(const float* stereo, size_t frames, std::string* error) {
    Impl& d = *d_;
    if (d.stopped) return false;
    d.in.reserve(d.in.size() + frames);
    for (size_t i = 0; i < frames; ++i) d.in.push_back(0.5f * (stereo[i * 2] + stereo[i * 2 + 1]));
    d.received += int64_t(frames);
    // (a chunk is separated once the one after it has begun, so that one is known to follow)
    while (d.inBase + int64_t(d.in.size()) > d.chunk * kHop + kChunk)
        if (!d.separateChunk(false, error)) return false;
    return true;
}

bool SpeakerSplitter::finish(std::string* error) {
    Impl& d = *d_;
    if (d.stopped) return false;
    const int64_t length = d.received;
    if (length == 0) return true;
    while (d.chunk == 0 || d.chunk * kHop < length) {
        const bool last = d.chunk * kHop + kChunk >= length;
        if (!d.separateChunk(last, error)) return false;
        if (last) break;
    }
    return d.handOut(length);
}

}  // namespace montage
