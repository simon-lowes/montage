#include "BanditSeparation.h"

#include <QFile>
#include <QString>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <complex>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#include "audio/RoomResponse.h"

#ifdef MONTAGE_WITH_ONNXRUNTIME
#if __has_include(<onnxruntime_cxx_api.h>)
#include <onnxruntime_cxx_api.h>
#else
#include <onnxruntime/onnxruntime_cxx_api.h>
#endif
#include "OrtSupport.h"
#endif

// The network without its weights (src/media/bandit-v2-eng.onnx), compiled in by CMake.
extern const unsigned char kBanditEngGraph[];
extern const size_t kBanditEngGraphSize;

namespace montage {

namespace {

constexpr const char* kGraphFile = "bandit-v2-eng.onnx";  // (English's; another language's graph is bandit-v2-<code>.onnx)

struct Language {
    const char* code;
    const char* name;
    const char* sha256;
};
// The authors' models (Zenodo record 12701995, version 1), each checkpoint-<code>.ckpt of 446680129 bytes. The record
// gives each file's MD5, which matched these files as downloaded.
constexpr Language kLanguages[] = {
    {"eng", "English", "3d14c48399ddb42be6fca6c316adc1b7d67d0e648e4e937359811aa6fa8b8cd2"},
    {"multi", "Many languages", "abcfccf65446752a057f4a302c941479a54b7560ebf8d7bca039d2ea98e64cfc"},
    {"deu", "German", "87ab6c9ec9677ddb7d344a8e3f62f9741837407a679dc8a7c8c0c359dfd05a13"},
    {"fra", "French", "bd4f998a0ab53f0b2d9fefe020479d31f44acd4ff0ce9a8f5685322add2a09f6"},
    {"spa", "Spanish", "d45be34bde0a822249a048386b9e4fa6ca3b5b6097c076b4f13afb0e07f777e8"},
    {"cmn", "Mandarin Chinese", "76487231b14b56f072f16f5e9c4f7d0a3e353f89b8bd86e0bc808ec870a6b6ea"},
    {"fao", "Faroese", "46d460eb86b925354e0c5794fdfdc56bc6ec04c1bba20d23715987eb0aff3d63"},
};
constexpr int64_t kCheckpointBytes = 446680129;

const Language& languageOf(const std::string& code) {
    for (const Language& l : kLanguages)
        if (code == l.code) return l;
    return kLanguages[0];
}

std::string checkpointName(const std::string& code) { return "checkpoint-" + code + ".ckpt"; }

// ---- Protobuf, as far as an ONNX model's external data goes ----

bool readVarint(const std::string& s, size_t& i, uint64_t& v) {
    v = 0;
    for (int shift = 0; shift < 64 && i < s.size(); shift += 7) {
        const auto b = static_cast<unsigned char>(s[i++]);
        v |= uint64_t(b & 0x7F) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}

void putVarint(std::string& out, uint64_t v) {
    while (v >= 0x80) {
        out += char((v & 0x7F) | 0x80);
        v >>= 7;
    }
    out += char(v);
}

// A message's fields copied as they are, except that each length-delimited field `number` is passed through `change`
// (which may rewrite it). False if the bytes are not a message.
bool rewriteFields(const std::string& in, std::string& out, uint64_t number, const std::function<bool(std::string&)>& change) {
    out.clear();
    size_t i = 0;
    while (i < in.size()) {
        const size_t begin = i;
        uint64_t key = 0;
        if (!readVarint(in, i, key)) return false;
        const uint64_t field = key >> 3;
        uint64_t n = 0;
        switch (key & 7) {
        case 0:
            if (!readVarint(in, i, n)) return false;
            break;
        case 1:
            i += 8;
            break;
        case 5:
            i += 4;
            break;
        case 2: {
            if (!readVarint(in, i, n) || n > in.size() - std::min(i, in.size())) return false;
            if (field == number) {
                std::string value = in.substr(i, size_t(n));
                if (!change(value)) return false;
                putVarint(out, key);
                putVarint(out, value.size());
                out += value;
                i += size_t(n);
                continue;
            }
            i += size_t(n);
            break;
        }
        default:
            return false;  // (groups, which ONNX does not use)
        }
        if (i > in.size()) return false;
        out.append(in, begin, i - begin);
    }
    return true;
}

}  // namespace

const std::vector<std::string>& dmeLanguages() {
    static const std::vector<std::string> codes = [] {
        std::vector<std::string> c;
        for (const Language& l : kLanguages) c.push_back(l.code);
        return c;
    }();
    return codes;
}

std::string dmeLanguageName(const std::string& language) {
    for (const Language& l : kLanguages)
        if (language == l.code) return l.name;
    return {};
}

const ModelPack& dmeModel(const std::string& language) {
    static const std::vector<ModelPack> packs = [] {
        std::vector<ModelPack> all;
        for (const Language& l : kLanguages) {
            ModelPack p;
            const std::string code = l.code;
            p.id = "bandit-v2-" + code;
            p.title = code == "eng" ? std::string("dialogue, music and effects model")
                                    : "dialogue, music and effects model (" + std::string(code == "multi" ? "many languages" : l.name) + ")";
            p.parentEnv = "MONTAGE_STEM_MODELS";
            p.urlEnv = "MONTAGE_DME_MODEL_URL";
            p.licence = "CC-BY-SA-4.0";
            p.files = {{checkpointName(code), "https://zenodo.org/records/12701995/files/" + checkpointName(code), l.sha256, kCheckpointBytes}};
            all.push_back(std::move(p));
        }
        return all;
    }();
    const Language& l = languageOf(language);
    return packs[size_t(&l - kLanguages)];
}

std::string onnxWithExternalData(const std::string& model, const std::string& location, int* changed) {
    int count = 0;
    // ModelProto.graph (7) > GraphProto.initializer (5) > TensorProto.external_data (13) > {key (1), value (2)}.
    auto entry = [&](std::string& e) {
        std::string keyName;
        std::string scratch;
        if (!rewriteFields(e, scratch, 1, [&](std::string& k) { keyName = k; return true; })) return false;
        if (keyName != "location") return true;
        ++count;
        std::string out;
        if (!rewriteFields(e, out, 2, [&](std::string& v) { v = location; return true; })) return false;
        e = out;
        return true;
    };
    auto tensor = [&](std::string& t) {
        std::string out;
        if (!rewriteFields(t, out, 13, entry)) return false;
        t = out;
        return true;
    };
    auto graph = [&](std::string& g) {
        std::string out;
        if (!rewriteFields(g, out, 5, tensor)) return false;
        g = out;
        return true;
    };
    std::string out;
    if (!rewriteFields(model, out, 7, graph)) out.clear();
    if (changed) *changed = out.empty() ? 0 : count;
    return out;
}

#ifndef MONTAGE_WITH_ONNXRUNTIME

struct BanditSplitter::Impl {};
BanditSplitter::BanditSplitter() = default;
BanditSplitter::~BanditSplitter() = default;
std::unique_ptr<BanditSplitter> BanditSplitter::create(StemSplitter::Output, std::string* error, const std::string&) {
    if (error) *error = "This build of Montage has no ONNX Runtime";
    return nullptr;
}
bool BanditSplitter::push(const float*, size_t, std::string*) { return false; }
bool BanditSplitter::finish(std::string*) { return false; }
std::unique_ptr<BanditSplitter> BanditSplitter::createWithMasks(StemSplitter::Output, Masks) { return nullptr; }
int64_t BanditSplitter::done() const { return 0; }
void BanditSplitter::setCancel(const std::atomic<bool>*) {}

#else

namespace {

// The chunks: the authors' 8 s, but every 6 s rather than every 1 s (a sixth of their work: the network is heavy),
// crossfaded over the 2 s they share, the first chunk from the start and the last to the end at full weight. The
// spectrogram inside each is torchaudio's (centred with reflection, normalised).
constexpr int kChunk = 8 * kDmeRate, kHop = 6 * kDmeRate, kFade = kChunk - kHop;
constexpr int kN = 2048, kStep = 512, kBins = kN / 2 + 1, kFrames = kChunk / kStep + 1, kStems = 3;

struct Model {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "montage-dme"};
    std::unique_ptr<OrtModel> session;
};

// The graph beside the checkpoint it names (rewritten when this Montage brings a different one).
bool writeGraph(const std::string& language, std::string& graphPath, std::string* error) {
    const ModelPack& pack = dmeModel(language);
    const QString dir = QString::fromStdString(pack.directory());
    const QByteArray english = QByteArray::fromRawData(reinterpret_cast<const char*>(kBanditEngGraph), qsizetype(kBanditEngGraphSize));
    QByteArray want = english;
    QString name = kGraphFile;
    if (pack.files[0].name != checkpointName("eng")) {
        const std::string renamed = onnxWithExternalData(english.toStdString(), pack.files[0].name);
        if (renamed.empty()) {
            if (error) *error = "The separation model's graph cannot be read";
            return false;
        }
        want = QByteArray::fromStdString(renamed);
        name = QString::fromStdString(pack.id) + QStringLiteral(".onnx");
    }
    graphPath = (dir + '/' + name).toStdString();
    QFile graph(QString::fromStdString(graphPath));
    if (graph.open(QIODevice::ReadOnly) && graph.readAll() == want) return true;
    graph.close();
    if (graph.open(QIODevice::WriteOnly | QIODevice::Truncate) && graph.write(want) == want.size()) return true;
    if (error) *error = "Cannot write the separation model into " + dir.toStdString();
    return false;
}

std::shared_ptr<Model> loadModel(const std::string& language, std::string* error) {
    static std::mutex m;
    // The last language's model, kept for the session (never torn down); a separation holds its own.
    static auto* cached = new std::pair<std::string, std::shared_ptr<Model>>;
    std::lock_guard lock(m);
    const ModelPack& pack = dmeModel(language);
    if (cached->second && cached->first == pack.id) return cached->second;
    if (!ortUsable(error)) return nullptr;
    if (!pack.installed()) {
        if (error) *error = "The " + pack.title + " is not downloaded";
        return nullptr;
    }
    if (!modelPackChecked(pack, error)) return nullptr;
    std::string graph;
    if (!writeGraph(language, graph, error)) return nullptr;
    try {
        cached->second.reset();  // (the one before is let go first: each holds its weights)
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
        *cached = {pack.id, model};
        return model;
    } catch (const Ort::Exception& e) {
        if (error) *error = std::string("The separation model could not be loaded: ") + e.what();
        return nullptr;
    }
}

}  // namespace

struct BanditSplitter::Impl {
    std::shared_ptr<Model> model;
    Masks masker;  // (instead of the model)
    StemSplitter::Output write;
    std::vector<float> window, fadeIn, envelope;
    float norm = 1;          // the spectrogram's normalisation (the window's energy, square-rooted)
    std::vector<float> in;   // interleaved stereo from inBase
    int64_t inBase = 0;
    int64_t received = 0;
    int64_t chunk = 0;       // the next chunk to separate
    std::vector<std::vector<float>> out;  // each stem, interleaved stereo from outBase
    int64_t outBase = 0;
    int64_t emitted = 0;
    bool stopped = false;
    const std::atomic<bool>* cancel = nullptr;

    // `last`: no chunk follows, so this one is heard at full weight to its end.
    bool separateChunk(bool last, std::string* error);
    bool handOut(int64_t upTo);
};

BanditSplitter::BanditSplitter() : d_(std::make_unique<Impl>()) {}
BanditSplitter::~BanditSplitter() = default;

std::unique_ptr<BanditSplitter> BanditSplitter::create(StemSplitter::Output write, std::string* error, const std::string& language) {
    auto model = loadModel(language, error);
    if (!model) return nullptr;
    auto s = createWithMasks(std::move(write), {});
    s->d_->model = model;
    return s;
}

std::unique_ptr<BanditSplitter> BanditSplitter::createWithMasks(StemSplitter::Output write, Masks masks) {
    std::unique_ptr<BanditSplitter> s(new BanditSplitter());
    Impl& d = *s->d_;
    d.masker = std::move(masks);
    d.write = std::move(write);
    // Periodic Hann windows, as torch.hann_window makes them.
    d.window.resize(kN);
    double energy = 0;
    for (int i = 0; i < kN; ++i) {
        d.window[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
        energy += double(d.window[size_t(i)]) * d.window[size_t(i)];
    }
    d.norm = float(std::sqrt(energy));
    d.fadeIn.resize(kFade);  // (and the fade out its complement: they add up to one)
    for (int i = 0; i < kFade; ++i) d.fadeIn[size_t(i)] = float(std::pow(std::sin(M_PI / 2 * (i + 0.5) / kFade), 2));
    // What the windows' squares add up to over the centred frames (torch.istft divides by it).
    d.envelope.assign(size_t(kChunk + kN), 0.0f);
    for (int f = 0; f < kFrames; ++f)
        for (int i = 0; i < kN; ++i) d.envelope[size_t(f * kStep + i)] += d.window[size_t(i)] * d.window[size_t(i)];
    d.out.assign(kStems, {});
    return s;
}

int64_t BanditSplitter::done() const { return d_->emitted; }
void BanditSplitter::setCancel(const std::atomic<bool>* cancel) { d_->cancel = cancel; }

bool BanditSplitter::Impl::handOut(int64_t upTo) {
    if (upTo <= emitted) return true;
    std::vector<std::vector<float>> blocks(kStems);
    const size_t from = size_t(emitted - outBase) * 2, to = size_t(upTo - outBase) * 2;
    for (int k = 0; k < kStems; ++k) {
        std::vector<float>& o = out[size_t(k)];
        if (o.size() < to) o.resize(to, 0.0f);
        blocks[size_t(k)].assign(o.begin() + std::ptrdiff_t(from), o.begin() + std::ptrdiff_t(to));
        o.erase(o.begin(), o.begin() + std::ptrdiff_t(to));
    }
    outBase = upTo;
    emitted = upTo;
    if (!write(blocks)) stopped = true;
    return !stopped;
}

bool BanditSplitter::Impl::separateChunk(bool last, std::string* error) {
    // Chunk c starts at c kHop, except that the last one ends where the input does (the network hears trailing
    // silence as nothing at all), and input shorter than a chunk is looped to fill one (played backwards as well, speech
    // can come out as effects).
    const int64_t from = chunk * kHop;
    const int64_t start = last ? std::max<int64_t>(0, std::min<int64_t>(from, received - kChunk)) : from;
    auto sample = [&](int64_t i, int c) {  // the chunk's i-th sample
        int64_t p = start + i;
        if (p >= received) p %= received;
        const size_t idx = size_t(p - inBase) * 2 + size_t(c);
        return idx < in.size() ? in[idx] : 0.0f;
    };
    // A chunk whose channels are the same (a mono recording) is separated once.
    bool same = true;
    for (int i = 0; i < kChunk && same; ++i) same = sample(i, 0) == sample(i, 1);
    const int channels = same ? 1 : 2;
    // Each channel's spectrogram [channels, T, F, 2], from the chunk reflected at its ends by half a frame.
    std::vector<float> spec(size_t(channels) * kFrames * kBins * 2);
    std::vector<std::complex<float>> buf(kN);
    std::vector<float> x(size_t(kChunk) + kN);
    for (int c = 0; c < channels; ++c) {
        for (int i = 0; i < kChunk + kN; ++i) {
            int j = i - kN / 2;
            if (j < 0) j = -j;
            if (j >= kChunk) j = 2 * (kChunk - 1) - j;
            x[size_t(i)] = sample(j, c);
        }
        for (int f = 0; f < kFrames; ++f) {
            for (int i = 0; i < kN; ++i) buf[size_t(i)] = x[size_t(f * kStep + i)] * window[size_t(i)];
            fftInPlace(buf, false);
            float* dst = &spec[(size_t(c) * kFrames + size_t(f)) * kBins * 2];
            for (int b = 0; b < kBins; ++b) dst[b * 2] = buf[size_t(b)].real() / norm, dst[b * 2 + 1] = buf[size_t(b)].imag() / norm;
        }
    }
    // The masks [2, S, T, F, 2].
    const size_t want = size_t(channels) * kStems * kFrames * kBins * 2;
    std::vector<float> masks;
    if (masker) {
        masks.assign(want, 0.0f);
        masker(channels, spec.data(), masks.data());
    } else try {
        Ort::MemoryInfo cpu = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const int64_t shape[4] = {channels, kFrames, kBins, 2};
        Ort::Value input = Ort::Value::CreateTensor<float>(cpu, spec.data(), spec.size(), shape, 4);
        const char* inName = "spectrogram";
        const char* outName = "masks";
        // A chunk takes seconds: a cancel stops it partway (ONNX Runtime ends the run with an error).
        Ort::RunOptions options;
        std::mutex guard;
        std::condition_variable wake;
        bool ran = false;
        std::thread watch;
        if (cancel)
            watch = std::thread([&] {
                std::unique_lock lock(guard);
                while (!ran && !cancel->load()) wake.wait_for(lock, std::chrono::milliseconds(50));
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
            if (cancel && cancel->load()) {
                if (error) *error = "Cancelled";
                return false;
            }
            throw;
        }
        finished();
        if (result.empty() || result[0].GetTensorTypeAndShapeInfo().GetElementCount() != want) {
            if (error) *error = "The separation model gave masks of the wrong size";
            return false;
        }
        const float* m = result[0].GetTensorData<float>();
        masks.assign(m, m + want);
    } catch (const Ort::Exception& e) {
        if (error) *error = std::string("The separation failed: ") + e.what();
        return false;
    }
    // Each stem: the masked spectrogram turned back into the chunk's sound, crossfaded with the chunks either side:
    // faded in over the kFade from `from` (before which the chunk before is heard alone), faded out over the kFade
    // where the next chunk begins.
    std::vector<float> y(size_t(kChunk) + kN);
    auto weight = [&](int64_t p) {
        if (chunk > 0 && p < from + kFade) return p < from ? 0.0f : fadeIn[size_t(p - from)];
        if (!last && p >= from + kHop) return 1.0f - fadeIn[size_t(p - from - kHop)];
        return 1.0f;
    };
    const int64_t first = std::max(start, outBase);  // (what comes before is out already, the chunk before's alone)
    const int64_t end = std::min<int64_t>(start + kChunk, received);
    for (int k = 0; k < kStems; ++k) {
        std::vector<float>& o = out[size_t(k)];
        const size_t need = size_t(end - outBase) * 2;
        if (o.size() < need) o.resize(need, 0.0f);
        for (int c = 0; c < channels; ++c) {
            std::fill(y.begin(), y.end(), 0.0f);
            for (int f = 0; f < kFrames; ++f) {
                const float* s = &spec[(size_t(c) * kFrames + size_t(f)) * kBins * 2];
                const float* m = &masks[(((size_t(c) * kStems + size_t(k)) * kFrames) + size_t(f)) * kBins * 2];
                for (int b = 0; b < kBins; ++b) {
                    const std::complex<float> v = std::complex<float>(s[b * 2], s[b * 2 + 1]) * std::complex<float>(m[b * 2], m[b * 2 + 1]) * norm;
                    buf[size_t(b)] = v;
                    if (b > 0 && b < kN / 2) buf[size_t(kN - b)] = std::conj(v);
                }
                buf[0] = buf[0].real(), buf[kN / 2] = buf[kN / 2].real();  // (a real signal's)
                fftInPlace(buf, true);
                for (int i = 0; i < kN; ++i) y[size_t(f * kStep + i)] += buf[size_t(i)].real() / kN * window[size_t(i)];
            }
            for (int64_t p = first; p < end; ++p) {
                const size_t at = size_t(p - start + kN / 2);
                const float v = y[at] / envelope[at] * weight(p);
                float* dst = &o[size_t(p - outBase) * 2];
                if (same) dst[0] += v, dst[1] += v;
                else dst[c] += v;
            }
        }
    }
    ++chunk;
    // Input before this chunk's start is no longer needed (the last chunk may begin before the next one would);
    // output before the next chunk is complete (up to the input's end).
    if (from > inBase) {
        const size_t drop = std::min(in.size(), size_t(from - inBase) * 2);
        in.erase(in.begin(), in.begin() + std::ptrdiff_t(drop));
        inBase = from;
    }
    return handOut(last ? end : std::min<int64_t>(chunk * kHop, received));
}

bool BanditSplitter::push(const float* stereo, size_t frames, std::string* error) {
    Impl& d = *d_;
    if (d.stopped) return false;
    d.in.insert(d.in.end(), stereo, stereo + frames * 2);
    d.received += int64_t(frames);
    // (a chunk is separated once the one after it has begun, so that one is known to follow)
    while (d.inBase + int64_t(d.in.size() / 2) > d.chunk * kHop + kChunk)
        if (!d.separateChunk(false, error)) return false;
    return true;
}

bool BanditSplitter::finish(std::string* error) {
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

#endif

}  // namespace montage
