// The windowed inference (estimateVideoDepth: windows, key frames, scale and shift alignment, blending) follows
// video_depth_anything/video_depth.py's infer_video_depth at DepthAnything/Video-Depth-Anything, Copyright (2025)
// Bytedance Ltd. and/or its affiliates, licensed under the Apache License, Version 2.0 (LICENSES/Apache-2.0.txt);
// modified: rewritten in C++ on ONNX Runtime for Montage.
#include "VideoDepth.h"
#include "core/Preferences.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

#include "Decoder.h"
#include "ImageSequence.h"
#include "SuperScale.h"
#include "core/Zip.h"
#include "core/Folders.h"
#include "render/GpuCompositor.h"
#include "render/VideoDepthGpu.h"

#ifdef MONTAGE_WITH_ONNXRUNTIME
#if __has_include(<onnxruntime_cxx_api.h>)
#include <onnxruntime_cxx_api.h>
#else
#include <onnxruntime/onnxruntime_cxx_api.h>
#endif
#include "OrtSupport.h"
#endif

// The network in three parts without its weights (src/media/vda-small-*.onnx), compiled in by CMake.
extern const unsigned char kVdaEncoderGraph[];
extern const size_t kVdaEncoderGraphSize;
extern const unsigned char kVdaTemporalGraph[];
extern const size_t kVdaTemporalGraphSize;
extern const unsigned char kVdaDecoderGraph[];
extern const size_t kVdaDecoderGraphSize;

namespace montage {

const ModelPack& videoDepthModel() {
    static const ModelPack pack = [] {
        ModelPack p;
        p.id = "video-depth";
        p.title = "video depth model";
        p.licence = "Apache-2.0";
        p.directoryEnv = "MONTAGE_VIDEO_DEPTH_MODEL";
        p.urlEnv = "MONTAGE_VIDEO_DEPTH_MODEL_URL";
        // The authors' release of the Small model (the only one under Apache-2.0; Base and Large are not for commercial use).
        p.files = {
            {"video_depth_anything_vits.pth",
             "https://huggingface.co/depth-anything/Video-Depth-Anything-Small/resolve/256875362cff76724b920335dfb4b29dd611f66e/"
             "video_depth_anything_vits.pth",
             "13379300b739e659f076a59d52e9801bd8d38c541a7e71f73bbca4dcfb013609", 116440756},
        };
        return p;
    }();
    return pack;
}

namespace {

struct Graph {
    const char* file;
    const unsigned char* bytes;
    size_t size;
};
const Graph kGraphs[3] = {{"vda-small-encoder.onnx", kVdaEncoderGraph, kVdaEncoderGraphSize},
                          {"vda-small-temporal.onnx", kVdaTemporalGraph, kVdaTemporalGraphSize},
                          {"vda-small-decoder.onnx", kVdaDecoderGraph, kVdaDecoderGraphSize}};

bool writeGraph(const QString& path, const Graph& g) {
    if (QFileInfo(path).isSymLink()) return false;
    const QByteArray bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(g.bytes), qsizetype(g.size));
    QFile f(path);
    if (f.open(QIODevice::ReadOnly) && f.readAll() == bytes) return true;
    f.close();
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == qint64(bytes.size());
}

// The weights the graphs name ("data/<key>"), unpacked from the checkpoint (a zip), and the graphs beside them. Done
// once; a stamp marks it complete. The graphs are compiled in, so a new Montage may bring new ones: the copies on disk
// are rewritten when they differ.
bool unpack(std::string* error) {
    const ModelPack& pack = videoDepthModel();
    if (!modelPackChecked(pack, error)) return false;
    const QString dir = QString::fromStdString(pack.directory());
    const QString dataDir = dir + "/data";
    const QString stamp = dataDir + "/unpacked-" + QString::fromStdString(pack.files[0].sha256.substr(0, 12));
    if (!QFile::exists(stamp)) {
        ZipReader zip;
        if (!zip.openFile(pack.path(pack.files[0]))) {
            if (error) *error = "The video depth download is damaged";
            return false;
        }
        if (!QDir().mkpath(dataDir)) {
            if (error) *error = "Cannot unpack the video depth model";
            return false;
        }
        int written = 0;
        for (const ZipReader::Entry& e : zip.entries()) {
            const size_t at = e.name.find("/data/");
            if (at == std::string::npos) continue;
            std::string targetPath;
            if (!resolveModelUnpackPath(dataDir.toStdString(), e.name.substr(at + 6), targetPath, error)) return false;
            std::string bytes;
            if (!zip.read(e, bytes, error)) return false;
            QFile f(QString::fromStdString(targetPath));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes.data(), qint64(bytes.size())) != qint64(bytes.size())) {
                if (error) *error = "Cannot write " + targetPath;
                return false;
            }
            ++written;
        }
        if (written == 0) {
            if (error) *error = "The video depth download is damaged";
            return false;
        }
    }
    for (const Graph& g : kGraphs)
        if (!writeGraph(dir + "/" + g.file, g)) {
            if (error) *error = "Cannot unpack the video depth model";
            return false;
        }
    if (!QFile::exists(stamp)) {
        if (QFileInfo(stamp).isSymLink()) {
            if (error) *error = "Cannot unpack the video depth model";
            return false;
        }
        QFile s(stamp);
        s.open(QIODevice::WriteOnly | QIODevice::Truncate);
    }
    return true;
}

// The picture size the model runs at for a w x h frame, as its authors size it: the short side at `size` (less for
// frames wider than 16:9), both sides multiples of 14 and neither below it.
void inferenceSize(int w, int h, int size, int& iw, int& ih) {
    size = std::max(14, size / 14 * 14);
    const double ratio = double(std::max(w, h)) / std::max(1, std::min(w, h));
    if (ratio > 1.78) size = std::max(14, int(std::lround(int(size * 1.78 / ratio) / 14.0)) * 14);
    const double k = double(size) / std::max(1, std::min(w, h));
    auto fit = [&](double x) {
        int y = int(std::lround(x / 14)) * 14;
        if (y < size) y = int(std::ceil(x / 14)) * 14;
        return std::max(14, y);
    };
    iw = fit(w * k), ih = fit(h * k);
}

// ---- The graphs' weights ----------------------------------------------------------------------------------------
// Each graph's initializers as ONNX writes them (protobuf: a ModelProto's graph, field 7, and its initializers, field 5,
// TensorProtos): name (8), dims (1), data type (2: 1 is float), the values in the graph (raw_data 9, float_data 4) or
// a file beside it (external_data 13: "location", "data/<key>").
struct Initializer {
    std::string name;
    std::vector<int64_t> dims;
    std::string location;       // ("" when the graph holds the values)
    std::vector<float> values;  // (the graph's own)
};

struct Proto {
    const unsigned char* p;
    const unsigned char* end;
    bool varint(uint64_t& v) {
        v = 0;
        for (int shift = 0; p < end && shift < 64; shift += 7) {
            const unsigned char c = *p++;
            v |= uint64_t(c & 0x7f) << shift;
            if (!(c & 0x80)) return true;
        }
        return false;
    }
    // The next field: its number, wire type, and (wire type 2) its bytes, or (0) its value.
    bool next(uint32_t& field, uint32_t& type, Proto& bytes, uint64_t& value) {
        uint64_t key;
        if (p >= end || !varint(key)) return false;
        field = uint32_t(key >> 3), type = uint32_t(key & 7);
        switch (type) {
        case 0: return varint(value);
        case 1:
            if (end - p < 8) return false;
            p += 8;
            return true;
        case 5:
            if (end - p < 4) return false;
            bytes = {p, p + 4};
            p += 4;
            return true;
        case 2: {
            uint64_t n;
            if (!varint(n) || uint64_t(end - p) < n) return false;
            bytes = {p, p + n};
            p += n;
            return true;
        }
        default: return false;
        }
    }
    std::string text() const { return std::string(reinterpret_cast<const char*>(p), size_t(end - p)); }
};

bool readInitializer(Proto t, Initializer& out) {
    uint32_t field, type;
    Proto bytes{nullptr, nullptr};
    uint64_t value = 0, dataType = 0;
    while (t.p < t.end) {
        if (!t.next(field, type, bytes, value)) return false;
        if (field == 1 && type == 0) out.dims.push_back(int64_t(value));
        else if (field == 1 && type == 2)
            while (bytes.p < bytes.end && bytes.varint(value)) out.dims.push_back(int64_t(value));
        else if (field == 2 && type == 0) dataType = value;
        else if (field == 8 && type == 2) out.name = bytes.text();
        else if ((field == 9 || field == 4) && type == 2) {
            const size_t n = size_t(bytes.end - bytes.p) / 4;
            out.values.resize(n);
            if (n) std::memcpy(out.values.data(), bytes.p, n * 4);
        } else if (field == 13 && type == 2) {
            std::string key, val;
            uint32_t f2, t2;
            Proto b2{nullptr, nullptr};
            uint64_t v2;
            while (bytes.p < bytes.end && bytes.next(f2, t2, b2, v2))
                if (f2 == 1 && t2 == 2) key = b2.text();
                else if (f2 == 2 && t2 == 2) val = b2.text();
            if (key == "location") out.location = val;
        }
    }
    return dataType == 1;
}

// A graph's float initializers.
std::vector<Initializer> initializers(const Graph& g) {
    std::vector<Initializer> out;
    Proto model{g.bytes, g.bytes + g.size}, bytes{nullptr, nullptr};
    uint32_t field, type;
    uint64_t value;
    while (model.next(field, type, bytes, value)) {
        if (field != 7 || type != 2) continue;
        Proto graph = bytes, item{nullptr, nullptr};
        while (graph.next(field, type, item, value)) {
            Initializer init;
            if (field == 5 && type == 2 && readInitializer(item, init)) out.push_back(std::move(init));
        }
    }
    return out;
}

size_t elements(const std::vector<int64_t>& dims) {
    size_t n = 1;
    for (int64_t d : dims) n *= size_t(std::max<int64_t>(0, d));
    return n;
}

}  // namespace

std::string videoDepthFolder(std::string* error) {
    const ModelPack& pack = videoDepthModel();
    if (!modelPackChecked(pack, error)) return {};
    static std::mutex m;
    std::lock_guard lock(m);
    if (!unpack(error)) return {};
    return pack.directory();
}

bool videoDepthWeights(const std::string& folder, std::map<std::string, VideoDepthTensor>& weights, std::string* error) {
    std::map<std::string, std::shared_ptr<const std::vector<float>>> files;  // (one file may hold several: equal weights)
    for (const Graph& g : kGraphs)
        for (Initializer& init : initializers(g)) {
            if (weights.count(init.name)) continue;
            VideoDepthTensor t;
            t.dims = init.dims;
            const size_t n = elements(init.dims);
            if (init.location.empty()) {
                if (init.values.size() != n) {
                    if (error) *error = "The video depth graphs are damaged (" + init.name + ")";
                    return false;
                }
                t.values = std::make_shared<const std::vector<float>>(std::move(init.values));
            } else if (auto it = files.find(init.location); it != files.end() && it->second->size() == n) {
                t.values = it->second;
            } else {
                QFile f(QString::fromStdString(folder) + "/" + QString::fromStdString(init.location));
                if (!f.open(QIODevice::ReadOnly) || f.size() != qint64(n * 4)) {
                    if (error) *error = "The video depth model's weights are missing or damaged (" + init.location + ")";
                    return false;
                }
                auto v = std::make_shared<std::vector<float>>(n);
                const QByteArray bytes = f.readAll();
                if (bytes.size() != qint64(n * 4)) {
                    if (error) *error = "The video depth model's weights could not be read (" + init.location + ")";
                    return false;
                }
                std::memcpy(v->data(), bytes.constData(), n * 4);
                files[init.location] = v;
                t.values = std::move(v);
            }
            weights[init.name] = std::move(t);
        }
    return true;
}

bool makeVideoDepthStandIn(const std::string& folder, unsigned seed, std::string* error) {
    const QString dir = QString::fromStdString(folder);
    if (!QDir().mkpath(dir + "/data")) {
        if (error) *error = "Cannot make " + folder;
        return false;
    }
    std::map<std::string, bool> written;
    uint64_t state = seed * 0x9E3779B97F4A7C15ull + 1;
    auto uniform = [&] {  // (in [-1, 1))
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return float(double(state >> 11) / double(uint64_t(1) << 53) * 2 - 1);
    };
    for (const Graph& g : kGraphs) {
        if (!writeGraph(dir + "/" + g.file, g)) {
            if (error) *error = "Cannot write the video depth graphs into " + folder;
            return false;
        }
        for (const Initializer& init : initializers(g)) {
            if (init.location.empty() || written.count(init.location)) continue;
            written[init.location] = true;
            // Scaled as a layer's weights are first drawn: over the square root of what each output sums (its fan-in),
            // the norms' scales about 1, biases and the rest small.
            const size_t n = elements(init.dims);
            const QString name = QString::fromStdString(init.name);
            const bool scale = name.endsWith(".gamma") || (name.contains("norm") && name.endsWith(".weight"));
            double k = 0.1;
            if (init.dims.size() >= 2 && !name.endsWith("pos_embed") && !name.endsWith(".pe") && !name.endsWith("cls_token"))
                k = 1 / std::sqrt(double(std::max<size_t>(1, n / size_t(std::max<int64_t>(1, init.dims[0])))));
            if (name.contains("resize_layers.0") || name.contains("resize_layers.1"))  // (transposed: in channels first)
                k = 1 / std::sqrt(double(std::max<int64_t>(1, init.dims[0])));
            std::vector<float> v(n);
            for (float& x : v) x = scale ? 1 + 0.2f * uniform() : float(k * uniform());
            QFile f(dir + "/" + QString::fromStdString(init.location));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                f.write(reinterpret_cast<const char*>(v.data()), qint64(n * 4)) != qint64(n * 4)) {
                if (error) *error = "Cannot write " + f.fileName().toStdString();
                return false;
            }
        }
    }
    return true;
}

namespace {
std::atomic<int> gBatchForTesting{0};
}  // namespace

int videoDepthBatch() {
    const int t = gBatchForTesting.load();
    return t > 0 ? t : 8;
}

void setVideoDepthBatchForTesting(int frames) { gBatchForTesting = std::max(0, frames); }

#ifndef MONTAGE_WITH_ONNXRUNTIME

bool videoDepthAvailable() { return false; }
std::shared_ptr<VideoDepthStages> videoDepthOnnx(const std::string&, std::string* error) {
    if (error) *error = "This build of Montage has no ONNX Runtime";
    return nullptr;
}
bool estimateVideoDepth(int, const std::function<bool(int, Image&)>&, const std::function<bool(int, const DepthMap&)>&, float&, float&, int,
                        const std::function<bool(double)>&, std::string* error) {
    if (error) *error = "This build of Montage has no ONNX Runtime";
    return false;
}
bool estimateVideoDepth(VideoDepthStages&, int, const std::function<bool(int, Image&)>&, const std::function<bool(int, const DepthMap&)>&, float&, float&, int,
                        const std::function<bool(double)>&, std::string* error) {
    if (error) *error = "This build of Montage has no ONNX Runtime";
    return false;
}

#else

bool videoDepthAvailable() { return true; }

namespace {

constexpr int kWindow = 32, kOverlap = 10, kInterp = 8, kAlign = kOverlap - kInterp;
constexpr int kKeyframes[kOverlap] = {0, 12, 24, 25, 26, 27, 28, 29, 30, 31};
constexpr int kChannels[4] = {48, 96, 192, 384};

bool logGpu() {
    static const bool on = [] {
        const char* v = std::getenv("MONTAGE_GPU_LOG");
        return v && *v && std::string(v) != "0";
    }();
    return on;
}

// The network's three parts on ONNX Runtime.
class OnnxStages : public VideoDepthStages {
public:
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "montage-video-depth"};
    std::unique_ptr<OrtModel> encoder, temporalModules, decoder;

    bool encode(const float* frames, int n, int h, int w, std::vector<float> (&layers)[4], std::string* error) override {
        return guarded(error, [&] {
            const int64_t shape[4] = {n, 3, 14 * h, 14 * w};
            Ort::Value tensor = Ort::Value::CreateTensor<float>(cpu_, const_cast<float*>(frames), size_t(n) * 3 * size_t(14 * h) * size_t(14 * w), shape, 4);
            const char* inNames[] = {"frames"};
            const char* outNames[] = {"layer1", "layer2", "layer3", "layer4"};
            auto result = encoder->Run(Ort::RunOptions{nullptr}, inNames, &tensor, 1, outNames, 4);
            for (int k = 0; k < 4; ++k) {
                const float* d = result[size_t(k)].GetTensorData<float>();
                layers[k].assign(d, d + size_t(n) * size_t(kChannels[k]) * size_t(h) * size_t(w));
            }
        });
    }
    bool temporal(const float* layer3, const float* layer4, int h, int w, std::vector<float>& path3, std::string* error) override {
        return guarded(error, [&] {
            const size_t grid = size_t(h) * size_t(w);
            const int64_t s3[4] = {kWindow, kChannels[2], h, w}, s4[4] = {kWindow, kChannels[3], h, w};
            Ort::Value tin[2] = {Ort::Value::CreateTensor<float>(cpu_, const_cast<float*>(layer3), size_t(kWindow) * kChannels[2] * grid, s3, 4),
                                 Ort::Value::CreateTensor<float>(cpu_, const_cast<float*>(layer4), size_t(kWindow) * kChannels[3] * grid, s4, 4)};
            const char* inNames[] = {"layer3", "layer4"};
            const char* outNames[] = {"path3"};
            auto out = temporalModules->Run(Ort::RunOptions{nullptr}, inNames, tin, 2, outNames, 1);
            const float* d = out[0].GetTensorData<float>();
            path3.assign(d, d + size_t(kWindow) * 64 * grid * 4);
        });
    }
    bool decode(const float* path3, const float* layer2, const float* layer1, int n, int h, int w, std::vector<float>& depth,
                std::string* error) override {
        return guarded(error, [&] {
            const size_t grid = size_t(h) * size_t(w);
            const int64_t sp[4] = {n, 64, 2 * h, 2 * w}, s1[4] = {n, kChannels[0], h, w}, s2[4] = {n, kChannels[1], h, w};
            Ort::Value in[3] = {Ort::Value::CreateTensor<float>(cpu_, const_cast<float*>(path3), size_t(n) * 64 * grid * 4, sp, 4),
                                Ort::Value::CreateTensor<float>(cpu_, const_cast<float*>(layer2), size_t(n) * kChannels[1] * grid, s2, 4),
                                Ort::Value::CreateTensor<float>(cpu_, const_cast<float*>(layer1), size_t(n) * kChannels[0] * grid, s1, 4)};
            const char* inNames[] = {"path3", "layer2", "layer1"};
            const char* outNames[] = {"depth"};
            auto out = decoder->Run(Ort::RunOptions{nullptr}, inNames, in, 3, outNames, 1);
            const float* d = out[0].GetTensorData<float>();
            depth.assign(d, d + size_t(n) * grid * 196);
        });
    }

private:
    Ort::MemoryInfo cpu_ = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    template <typename F>
    static bool guarded(std::string* error, F&& f) {
        try {
            f();
            return true;
        } catch (const Ort::Exception& e) {
            if (error) *error = std::string("Video depth estimation failed: ") + e.what();
        } catch (const std::bad_alloc&) {
            if (error) *error = "Not enough memory for the video depth analysis: try a smaller size";
        }
        return false;
    }
};

std::shared_ptr<OnnxStages> openOnnx(const std::string& folder, ModelRuns where, std::string* error) {
    if (!ortUsable(error)) return nullptr;
    try {
        auto stages = std::make_shared<OnnxStages>();
        Ort::SessionOptions so;
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        std::unique_ptr<OrtModel>* into[3] = {&stages->encoder, &stages->temporalModules, &stages->decoder};
        for (int i = 0; i < 3; ++i) {
            const QString file = QString::fromStdString(folder) + "/" + kGraphs[i].file;
#ifdef _WIN32
            const std::wstring path = file.toStdWString();
#else
            const std::string path = file.toStdString();
#endif
            *into[i] = openModel(stages->env, path.c_str(), so, where);
        }
        return stages;
    } catch (const Ort::Exception& e) {
        if (error) *error = std::string("The video depth model could not be loaded: ") + e.what();
        return nullptr;
    }
}

// One frame's four projected feature maps (48, 96, 192 and 384 channels on the h x w patch grid).
struct Features {
    std::vector<float> f[4];
};

// Least squares s, b with s * pred + b ≈ target (MiDaS's scale and shift).
void scaleAndShift(const std::vector<const std::vector<float>*>& pred, const std::vector<const std::vector<float>*>& target, double& s,
                   double& b) {
    double a00 = 0, a01 = 0, a11 = 0, b0 = 0, b1 = 0;
    for (size_t k = 0; k < pred.size(); ++k)
        for (size_t i = 0; i < pred[k]->size(); ++i) {
            const double p = (*pred[k])[i], t = (*target[k])[i];
            a00 += p * p, a01 += p, a11 += 1, b0 += p * t, b1 += t;
        }
    const double det = a00 * a11 - a01 * a01;
    if (std::fabs(det) < 1e-12) {
        s = 1, b = 0;
        return;
    }
    s = (a11 * b0 - a01 * b1) / det;
    b = (-a01 * b0 + a00 * b1) / det;
}

}  // namespace

std::shared_ptr<VideoDepthStages> videoDepthOnnx(const std::string& folder, std::string* error) {
    // (A folder named, a test's stand-in model, on the processor: what the GPU's are checked against.)
    if (!folder.empty()) return openOnnx(folder, ModelRuns::OnProcessor, error);
    static std::mutex m;
    static auto* cached = new std::shared_ptr<OnnxStages>();  // kept for the session, never torn down
    std::lock_guard lock(m);
    if (keptReady(*cached, [](auto& k) { return std::vector{k.encoder.get(), k.temporalModules.get(), k.decoder.get()}; })) return *cached;
    if (!ortUsable(error)) return nullptr;
    const std::string dir = videoDepthFolder(error);
    if (dir.empty()) return nullptr;
    *cached = openOnnx(dir, ModelRuns::Anywhere, error);
    return *cached;
}

using StageRun = std::function<bool(const std::function<bool(VideoDepthStages&, std::string*)>&)>;
bool estimateOn(const StageRun& run, int count, const std::function<bool(int, Image&)>& frameAt,
                const std::function<bool(int, const DepthMap&)>& sink, float& lo, float& hi, int size,
                const std::function<bool(double)>& progress, std::string* error);

bool estimateVideoDepth(VideoDepthStages& stages, int count, const std::function<bool(int, Image&)>& frameAt,
                        const std::function<bool(int, const DepthMap&)>& sink, float& lo, float& hi, int size,
                        const std::function<bool(double)>& progress, std::string* error) {
    lo = 0, hi = 1;
    if (count <= 0) {
        if (error) *error = "No frames";
        return false;
    }
    return estimateOn([&](const std::function<bool(VideoDepthStages&, std::string*)>& stage) { return stage(stages, error); }, count,
                      frameAt, sink, lo, hi, size, progress, error);
}

bool estimateVideoDepth(int count, const std::function<bool(int, Image&)>& frameAt, const std::function<bool(int, const DepthMap&)>& sink,
                        float& lo, float& hi, int size, const std::function<bool(double)>& progress, std::string* error) {
    lo = 0, hi = 1;
    if (count <= 0) {
        if (error) *error = "No frames";
        return false;
    }
    // The GPU's stages where it runs networks (one in name only, a renderer on the processor, is no faster than ONNX
    // Runtime but many times slower), else ONNX Runtime's; should the GPU fail, ONNX Runtime's from there on.
    std::shared_ptr<VideoDepthStages> onGpu;
    if (std::string why; gpu::runsNets(&why) && !gpu::onProcessor()) {
        const std::string dir = videoDepthFolder(error);
        if (dir.empty()) return false;
        onGpu = videoDepthGpu(dir, &why);
        if (!onGpu && logGpu()) std::fprintf(stderr, "montage gpu: video depth on ONNX Runtime: %s\n", why.c_str());
    }
    return estimateVideoDepth(std::move(onGpu), [](std::string* e) { return videoDepthOnnx({}, e); }, count, frameAt, sink, lo, hi, size, progress, error);
}

bool estimateVideoDepth(std::shared_ptr<VideoDepthStages> onGpu, const std::function<std::shared_ptr<VideoDepthStages>(std::string*)>& makeOnnx,
                        int count, const std::function<bool(int, Image&)>& frameAt, const std::function<bool(int, const DepthMap&)>& sink,
                        float& lo, float& hi, int size, const std::function<bool(double)>& progress, std::string* error) {
    lo = 0, hi = 1;
    if (count <= 0) {
        if (error) *error = "No frames";
        return false;
    }
    std::shared_ptr<VideoDepthStages> onnx;
    if (!onGpu && !(onnx = makeOnnx(error))) return false;
    auto run = [&](const std::function<bool(VideoDepthStages&, std::string*)>& stage) {
        if (onGpu) {
            std::string why;
            if (stage(*onGpu, &why)) return true;
            const bool part = onGpu->tooLarge();
            if (logGpu()) std::fprintf(stderr, "montage gpu: %s: %s\n", part ? "a part of video depth on ONNX Runtime" : "video depth on ONNX Runtime from here", why.c_str());
            if (!part) onGpu.reset();
        }
        if (!onnx && !(onnx = makeOnnx(error))) return false;
        return stage(*onnx, error);
    };
    return estimateOn(run, count, frameAt, sink, lo, hi, size, progress, error);
}

bool estimateOn(const StageRun& run, int count, const std::function<bool(int, Image&)>& frameAt,
                const std::function<bool(int, const DepthMap&)>& sink, float& lo, float& hi, int size,
                const std::function<bool(double)>& progress, std::string* error) {
    int W = 0, H = 0, ph = 0, pw = 0;
    const float mean[3] = {0.485f, 0.456f, 0.406f}, stdev[3] = {0.229f, 0.224f, 0.225f};
    auto cancelled = [&] {
        if (error) *error = "Cancelled";
        return false;
    };
    // Frames first .. first + n - 1 (the last one again past the end, as the authors pad) through the encoder, as one
    // batch.
    auto encode = [&](int first, int n, Features* out) {
        std::vector<float> input;
        size_t plane = 0;
        for (int k = 0; k < n; ++k) {
            Image img;
            if (!frameAt(std::clamp(first + k, 0, count - 1), img) || img.empty()) {
                if (error && error->empty()) *error = "A frame could not be read";
                return false;
            }
            if (!W) {
                inferenceSize(img.width, img.height, size, W, H);
                ph = H / 14, pw = W / 14;
            }
            const Image small = img.width == W && img.height == H ? img : resizeImage(img, W, H);
            plane = size_t(W) * size_t(H);
            if (input.empty()) input.resize(plane * 3 * size_t(n));
            float* in = input.data() + plane * 3 * size_t(k);
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) {
                    const float* p = small.at(x, y);
                    const float a = p[3] > 1e-6f ? p[3] : 1.0f;
                    for (int c = 0; c < 3; ++c)
                        in[size_t(c) * plane + size_t(y) * size_t(W) + size_t(x)] = (std::clamp(p[c] / a, 0.0f, 1.0f) - mean[c]) / stdev[c];
                }
        }
        std::vector<float> layers[4];
        if (!run([&](VideoDepthStages& st, std::string* why) { return st.encode(input.data(), n, ph, pw, layers, why); })) return false;
        const size_t grid = size_t(ph) * size_t(pw);
        for (int k = 0; k < n; ++k)
            for (int l = 0; l < 4; ++l) {
                const size_t each = size_t(kChannels[l]) * grid;
                if (layers[l].size() < each * size_t(n)) {
                    if (error) *error = "The video depth encoder gave too little";
                    return false;
                }
                out[k].f[l].assign(layers[l].begin() + std::ptrdiff_t(each * size_t(k)), layers[l].begin() + std::ptrdiff_t(each * size_t(k + 1)));
            }
        return true;
    };
    // How many frames go through the encoder, and the decoder, at once: up to videoDepthBatch(), fewer where a batch's
    // largest working buffer would pass 64 M values (the encoder's hidden layer, the decoder's picture at full size), or
    // what a shader of the GPU may read of a buffer, where that is less (128 MB on many: a batch past it is refused
    // there, and the whole run would go to the processor).
    const size_t readable = gpu::storageBufferLimit() / sizeof(float);
    const size_t mostValues = readable > 0 ? std::min(size_t(64) << 20, readable) : size_t(64) << 20;
    auto batchOf = [&](size_t perFrame) {
        return std::clamp(int(std::min<size_t>(size_t(videoDepthBatch()), mostValues / std::max<size_t>(1, perFrame))), 1, kWindow);
    };
    const int step = kWindow - kOverlap;
    const int windows = (count + step - 1) / step;
    std::vector<Features> previous;  // the last window's key frames (kKeyframes), which start the next
    std::deque<std::pair<int, DepthMap>> tail;  // aligned frames not yet given out: the last eight are blended again
    std::vector<float> ref[kAlign];  // what each window is aligned to: the first frame's depth, and the last window's twelfth
    std::vector<float> samples;      // of every frame given out, for the run's percentiles (thinned to stay small)
    size_t thin = 1;                 // (every thin-th sample of a frame's 4096 kept)
    constexpr size_t kMostSamples = size_t(1) << 21;
    int given = 0;
    auto giveOut = [&](int upTo) {
        while (!tail.empty() && tail.front().first < upTo) {
            const auto& [index, map] = tail.front();
            if (index < count) {
                if (!sink(index, map)) return cancelled();
                const size_t stride = std::max<size_t>(1, map.values.size() / 4096) * thin;
                for (size_t i = 0; i < map.values.size(); i += stride) samples.push_back(map.values[i]);
                if (samples.size() > kMostSamples) {  // (a long clip: every other kept, and half as many from now on)
                    for (size_t i = 0; 2 * i < samples.size(); ++i) samples[i] = samples[2 * i];
                    samples.resize((samples.size() + 1) / 2);
                    thin *= 2;
                }
                given = index + 1;
            }
            tail.pop_front();
        }
        return true;
    };
    try {
        for (int w = 0; w < windows; ++w) {
            if (progress && !progress(double(w) / windows)) return cancelled();
            const int start = w * step;
            std::vector<Features> inputs(kWindow);
            int i0 = 0;
            if (w > 0)
                for (; i0 < kOverlap; ++i0) inputs[size_t(i0)] = std::move(previous[size_t(i0)]);
            if (!W) {  // (the first frame: the size known)
                if (!encode(start + i0, 1, &inputs[size_t(i0)])) return false;
                ++i0;
            }
            const int encodeBatch = batchOf(size_t(1 + ph * pw) * 4 * 384);
            for (int i = i0; i < kWindow;) {
                const int n = std::min(encodeBatch, kWindow - i);
                if (!encode(start + i, n, &inputs[size_t(i)])) return false;
                i += n;
            }
            // The window's temporal pass.
            const size_t grid = size_t(ph) * size_t(pw);
            std::vector<float> l3(size_t(kWindow) * kChannels[2] * grid), l4(size_t(kWindow) * kChannels[3] * grid);
            for (int i = 0; i < kWindow; ++i) {
                std::copy(inputs[size_t(i)].f[2].begin(), inputs[size_t(i)].f[2].end(), l3.begin() + std::ptrdiff_t(size_t(i) * kChannels[2] * grid));
                std::copy(inputs[size_t(i)].f[3].begin(), inputs[size_t(i)].f[3].end(), l4.begin() + std::ptrdiff_t(size_t(i) * kChannels[3] * grid));
            }
            std::vector<float> path3;
            if (!run([&](VideoDepthStages& st, std::string* why) { return st.temporal(l3.data(), l4.data(), ph, pw, path3, why); }))
                return false;
            const size_t p3frame = 64 * grid * 4;
            // Each frame's depth.
            std::vector<DepthMap> depth(kWindow);
            const int decodeBatch = batchOf(size_t(32) * size_t(W) * size_t(H));
            for (int i = 0; i < kWindow;) {
                const int n = std::min(decodeBatch, kWindow - i);
                std::vector<float> l2, l1, d;
                for (int k = 0; k < n; ++k) {
                    const Features& f = inputs[size_t(i + k)];
                    l2.insert(l2.end(), f.f[1].begin(), f.f[1].end());
                    l1.insert(l1.end(), f.f[0].begin(), f.f[0].end());
                }
                if (!run([&](VideoDepthStages& st, std::string* why) {
                        return st.decode(path3.data() + size_t(i) * p3frame, l2.data(), l1.data(), n, ph, pw, d, why);
                    }))
                    return false;
                const size_t plane = size_t(W) * size_t(H);
                if (d.size() < plane * size_t(n)) {
                    if (error) *error = "The video depth decoder gave too little";
                    return false;
                }
                for (int k = 0; k < n; ++k) {
                    depth[size_t(i + k)].values.assign(d.begin() + std::ptrdiff_t(plane * size_t(k)), d.begin() + std::ptrdiff_t(plane * size_t(k + 1)));
                    depth[size_t(i + k)].width = W, depth[size_t(i + k)].height = H;
                }
                i += n;
            }
            // Aligned to what came before, as the authors align windows.
            if (w == 0) {
                for (int i = 0; i < kWindow; ++i) tail.emplace_back(i, depth[size_t(i)]);
                ref[0] = depth[0].values;
                ref[1] = depth[size_t(kKeyframes[1])].values;
            } else {
                double s, b;
                scaleAndShift({&depth[0].values, &depth[1].values}, {&ref[0], &ref[1]}, s, b);
                auto fitted = [&](DepthMap& m) {
                    for (float& v : m.values) v = std::max(0.0f, float(v * s + b));
                };
                // The last eight aligned frames are these windows' inputs 2 to 9 too: blended from the old to the new.
                for (int k = 0; k < kInterp; ++k) {
                    DepthMap& post = depth[size_t(kAlign + k)];
                    fitted(post);
                    DepthMap& pre = tail[tail.size() - size_t(kInterp) + size_t(k)].second;
                    const float wt = float(k) / float(kInterp - 1);
                    for (size_t i = 0; i < pre.values.size() && i < post.values.size(); ++i)
                        pre.values[i] = pre.values[i] * (1 - wt) + post.values[i] * wt;
                }
                for (int i = kOverlap; i < kWindow; ++i) {
                    fitted(depth[size_t(i)]);
                    tail.emplace_back(start + i, depth[size_t(i)]);
                }
                ref[1] = depth[size_t(kKeyframes[1])].values;
            }
            previous.assign(size_t(kOverlap), Features{});
            for (int i = 0; i < kOverlap; ++i) previous[size_t(i)] = std::move(inputs[size_t(kKeyframes[i])]);
            // Every frame but the last eight is final.
            if (!giveOut(start + kWindow - kInterp)) return false;
        }
        if (!giveOut(count)) return false;
    } catch (const std::bad_alloc&) {
        if (error) *error = "Not enough memory for the video depth analysis: try a smaller size";
        return false;
    }
    if (given < count) {
        if (error) *error = "Video depth estimation gave too few frames";
        return false;
    }
    if (!samples.empty()) {
        const size_t a = samples.size() / 100, z = samples.size() - 1 - samples.size() / 100;
        std::nth_element(samples.begin(), samples.begin() + std::ptrdiff_t(a), samples.end());
        lo = samples[a];
        std::nth_element(samples.begin(), samples.begin() + std::ptrdiff_t(z), samples.end());
        hi = std::max(samples[z], lo + 1e-6f);
    }
    if (progress) progress(1.0);
    return true;
}

#endif

// ---- Kept analyses ------------------------------------------------------------------------------------------------
// A file per analysed media file, named by a hash of its path:
//   "MDEP" version(u32=2) mediaSize(i64) mediaModified(i64 ms) start(f64) step(f64) frame(f64: the media's frame, s)
//   count(i32) width(i32) height(i32)
//   lo(f32) hi(f32) pathLength(u32) path offsets[count + 1](u64), then each frame: its least and greatest disparity
//   (f32, f32) and its values as 12 bits between them (in 16), each row's differences from the left, deflated
//   (qCompress). (Twelve bits are 4096 steps across the frame's depth, finer than its effects tell; 16 kept the model's
//   noise and took over twice the room.) The folder is kept under a size: the analyses longest unchanged go first.

std::string videoDepthCacheDirectory() {
    if (const QString chosen = prefs::text(QStringLiteral("media/depthCache")); !chosen.isEmpty()) return chosen.toStdString();
    return (cacheFolder() + "/depth").toStdString();
}

namespace {

constexpr uint32_t kKeptVersion = 2;

QString keptPath(const std::string& media) {
    const QString abs = QFileInfo(QString::fromStdString(media)).absoluteFilePath();
    const QByteArray hash = QCryptographicHash::hash(abs.toUtf8(), QCryptographicHash::Sha1).toHex().left(24);
    return QString::fromStdString(videoDepthCacheDirectory()) + "/" + QString::fromLatin1(hash) + ".mdepth";
}

struct Kept {
    int64_t mediaSize = 0, mediaModified = 0;
    double start = 0, step = 0, frame = 0;
    int count = 0, width = 0, height = 0;
    float lo = 0, hi = 1;
    std::string path;
    std::vector<uint64_t> offsets;
};

template <typename T>
bool readValue(QFile& f, T& v) {
    return f.read(reinterpret_cast<char*>(&v), sizeof v) == qint64(sizeof v);
}
template <typename T>
void writeValue(QByteArray& out, const T& v) {
    out.append(reinterpret_cast<const char*>(&v), qsizetype(sizeof v));
}

// The file's size and modification time (of the file on disk: a path read with Interpret Footage settings is its file's).
bool mediaStamp(const std::string& media, int64_t& size, int64_t& modified) {
    const QFileInfo fi(QString::fromStdString(mediaFileOnDisk(media)));
    if (!fi.exists()) return false;
    size = fi.size();
    modified = fi.lastModified().toMSecsSinceEpoch();
    return true;
}

bool readKept(const QString& file, Kept& k) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return false;
    char magic[4];
    uint32_t version = 0, length = 0;
    if (f.read(magic, 4) != 4 || std::memcmp(magic, "MDEP", 4) != 0 || !readValue(f, version) || version != kKeptVersion) return false;
    if (!readValue(f, k.mediaSize) || !readValue(f, k.mediaModified) || !readValue(f, k.start) || !readValue(f, k.step) ||
        !readValue(f, k.frame) || !readValue(f, k.count) || !readValue(f, k.width) || !readValue(f, k.height) || !readValue(f, k.lo) || !readValue(f, k.hi) ||
        !readValue(f, length) || length > 65536 || k.count <= 0 || k.width <= 0 || k.height <= 0 || !(k.frame > 0) || !(k.step > 0))
        return false;
    const QByteArray path = f.read(length);
    if (path.size() != qsizetype(length)) return false;
    k.path = path.toStdString();
    k.offsets.resize(size_t(k.count) + 1);
    const qint64 bytes = qint64(k.offsets.size() * sizeof(uint64_t));
    return f.read(reinterpret_cast<char*>(k.offsets.data()), bytes) == bytes && k.offsets.back() <= uint64_t(f.size());
}

QByteArray packFrame(const DepthMap& m) {
    float a = m.values.empty() ? 0.0f : m.values[0], z = a;
    for (float v : m.values) a = std::min(a, v), z = std::max(z, v);
    const float span = std::max(1e-12f, z - a);
    QByteArray raw(qsizetype(m.values.size() * 2), Qt::Uninitialized);
    auto* q = reinterpret_cast<uint16_t*>(raw.data());
    for (int y = 0; y < m.height; ++y) {
        uint16_t left = 0;
        for (int x = 0; x < m.width; ++x) {
            const size_t i = size_t(y) * size_t(m.width) + size_t(x);
            const auto v = uint16_t(std::lround(std::clamp((m.values[i] - a) / span, 0.0f, 1.0f) * 4095));
            q[i] = uint16_t(v - left);
            left = v;
        }
    }
    QByteArray out;
    writeValue(out, a);
    writeValue(out, z);
    out.append(qCompress(raw, 6));
    return out;
}

bool unpackFrame(const QByteArray& blob, const Kept& k, DepthMap& out) {
    if (blob.size() < 8) return false;
    float a, z;
    std::memcpy(&a, blob.constData(), 4);
    std::memcpy(&z, blob.constData() + 4, 4);
    const QByteArray raw = qUncompress(reinterpret_cast<const uchar*>(blob.constData() + 8), qsizetype(blob.size() - 8));
    const size_t n = size_t(k.width) * size_t(k.height);
    if (size_t(raw.size()) != n * 2) return false;
    const auto* q = reinterpret_cast<const uint16_t*>(raw.constData());
    out.width = k.width, out.height = k.height;
    out.values.resize(n);
    // Stretched as the whole analysis is: 0 at its 1st percentile, 1 at its 99th.
    const float span = std::max(1e-6f, k.hi - k.lo);
    for (int y = 0; y < k.height; ++y) {
        uint16_t v = 0;
        for (int x = 0; x < k.width; ++x) {
            const size_t i = size_t(y) * size_t(k.width) + size_t(x);
            v = uint16_t(v + q[i]);
            const float d = a + (z - a) * (v / 4095.0f);
            out.values[i] = std::clamp((d - k.lo) / span, 0.0f, 1.0f);
        }
    }
    return true;
}

std::mutex gKeptMutex;
struct KeptEntry {
    QString file;
    int64_t stamp = 0;  // the kept file's modification time and size, as read (0: none there)
    std::shared_ptr<const Kept> kept;  // (null: none for the file as it is)
};
std::map<std::string, KeptEntry> gKept;  // by media path
std::deque<std::pair<std::string, std::shared_ptr<const DepthMap>>> gFrames;  // recently read frames, by "<file>|<stamp>|<index>"

int64_t keptStamp(const QString& file) {
    const QFileInfo fi(file);
    return fi.exists() ? fi.lastModified().toMSecsSinceEpoch() * 4096 + (fi.size() & 4095) : 0;
}

// The kept analysis of `media` as the file is now, or null; read again when it or the kept file changes (another
// process may analyse it).
std::shared_ptr<const Kept> keptFor(const std::string& media, QString& file, int64_t& stamp) {
    int64_t size, modified;
    if (!mediaStamp(media, size, modified)) return nullptr;
    const QString path = keptPath(media);
    const int64_t now = keptStamp(path);
    std::lock_guard lock(gKeptMutex);
    auto it = gKept.find(media);
    if (it == gKept.end() || it->second.stamp != now ||
        (it->second.kept && (it->second.kept->mediaSize != size || it->second.kept->mediaModified != modified))) {
        auto k = std::make_shared<Kept>();
        if (!now || !readKept(path, *k) || k->mediaSize != size || k->mediaModified != modified) k.reset();
        if (gKept.size() > 64) gKept.clear();
        it = gKept.insert_or_assign(media, KeptEntry{path, now, std::shared_ptr<const Kept>(k)}).first;
    }
    file = it->second.file;
    stamp = it->second.stamp;
    return it->second.kept;
}

std::shared_ptr<const DepthMap> keptFrame(const QString& file, int64_t stamp, const Kept& k, int index) {
    const std::string key = file.toStdString() + "|" + std::to_string(stamp) + "|" + std::to_string(index);
    {
        std::lock_guard lock(gKeptMutex);
        for (const auto& [name, map] : gFrames)
            if (name == key) return map;
    }
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(qint64(k.offsets[size_t(index)]))) return nullptr;
    const QByteArray blob = f.read(qint64(k.offsets[size_t(index) + 1] - k.offsets[size_t(index)]));
    f.close();
    if (keptStamp(file) != stamp) return nullptr;  // (analysed again meanwhile: not this header's frame)
    auto map = std::make_shared<DepthMap>();
    if (!unpackFrame(blob, k, *map)) return nullptr;
    std::lock_guard lock(gKeptMutex);
    gFrames.emplace_front(key, map);
    if (gFrames.size() > 8) gFrames.pop_back();
    return map;
}

}  // namespace

bool analysedDepthRange(const std::string& path, double& start, double& end, double* step) {
    QString file;
    int64_t stamp;
    auto k = keptFor(path, file, stamp);
    if (!k) return false;
    start = k->start;
    end = k->start + k->step * (k->count - 1);
    if (step) *step = k->step;
    return true;
}

std::string analysedDepthStamp(const std::string& path) {
    QString file;
    int64_t stamp;
    const auto k = keptFor(path, file, stamp);
    if (!k) return {};
    // (and its stretch, which shareAnalysedDepthRange changes in place: a disk that keeps times to a second or two may
    // give the file the time it had)
    return std::to_string(stamp) + "/" + QByteArray::number(k->lo, 'g', 9).toStdString() + "/" + QByteArray::number(k->hi, 'g', 9).toStdString();
}

std::shared_ptr<const DepthMap> analysedDepth(const std::string& path, double seconds) {
    QString file;
    int64_t stamp;
    auto k = keptFor(path, file, stamp);
    if (!k) return nullptr;
    // The frame shown at that time (the one starting at or before it), not a mix of it and the next.
    const double shown = std::floor(seconds / k->frame + 1e-4) * k->frame;
    const double pos = (shown - k->start) / k->step;
    if (pos < -1 || pos > k->count) return nullptr;
    const double at = std::clamp(pos, 0.0, double(k->count - 1));
    const int i0 = int(std::floor(at + 1e-3));
    const double frac = std::max(0.0, at - i0);
    if (frac < 1e-3 || i0 + 1 >= k->count) return keptFrame(file, stamp, *k, std::min(i0, k->count - 1));
    if (frac > 1 - 1e-3) return keptFrame(file, stamp, *k, i0 + 1);
    // Between two analysed frames (footage above 30 frames a second, analysed every few): the two mixed.
    auto a = keptFrame(file, stamp, *k, i0), b = keptFrame(file, stamp, *k, i0 + 1);
    if (!a || !b) return a ? a : b;
    auto mixed = std::make_shared<DepthMap>(*a);
    const float t = float(frac);
    for (size_t i = 0; i < mixed->values.size() && i < b->values.size(); ++i) mixed->values[i] += (b->values[i] - mixed->values[i]) * t;
    return mixed;
}

std::shared_ptr<const DepthMap> frameDepth(const Image& img, const std::string& path, double seconds) {
    if (!path.empty() && seconds >= 0)
        if (auto d = analysedDepth(path, seconds)) return d;
    if (depthAvailable() && depthModel().installed()) return cachedDepth(img);
    return nullptr;
}

bool analyzeVideoDepth(const FramesOf& media, double start, double end, int size, const std::function<bool(double)>& progress,
                       std::string* error) {
    return analyzeVideoDepth(
        media, start, end,
        [&](int count, const std::function<bool(int, Image&)>& frameAt, const std::function<bool(int, const DepthMap&)>& sink, float& lo,
            float& hi) { return estimateVideoDepth(count, frameAt, sink, lo, hi, size, progress, error); },
        size, error);
}

bool shareAnalysedDepthRange(const std::vector<std::string>& paths, std::string* error) {
    float lo = 0, hi = 0;
    std::vector<QString> files;
    for (const std::string& path : paths) {
        QString file;
        int64_t stamp;
        const auto k = keptFor(path, file, stamp);
        if (!k) {
            if (error) *error = "There is no depth analysis of " + path;
            return false;
        }
        lo = files.empty() ? k->lo : std::min(lo, k->lo), hi = files.empty() ? k->hi : std::max(hi, k->hi);
        files.push_back(file);
    }
    // (the header's stretch rewritten in place: after the magic, version, media stamp, times and sizes; the file marked
    // changed, so that what was made from it before, here or in another process, is told from what is made now: a
    // millisecond on at least, or the second or two that the disk keeps times to)
    constexpr qint64 kStretchAt = 4 + 4 + 2 * 8 + 3 * 8 + 3 * 4;
    for (const QString& file : files) {
        QFile f(file);
        const QDateTime was = QFileInfo(file).lastModified();
        QByteArray range;
        writeValue(range, lo);
        writeValue(range, hi);
        if (!f.open(QIODevice::ReadWrite) || !f.seek(kStretchAt) || f.write(range) != range.size() || !f.flush()) {
            if (error) *error = "Cannot write " + file.toStdString();
            return false;
        }
        for (const qint64 on : {1, 1000, 2000}) {
            f.setFileTime(std::max(QDateTime::currentDateTime(), was.addMSecs(on)), QFileDevice::FileModificationTime);
            if (QFileInfo(file).lastModified() > was) break;
        }
    }
    std::lock_guard lock(gKeptMutex);
    for (const std::string& path : paths) gKept.erase(path);
    gFrames.clear();
    return true;
}

bool analyzeVideoDepth(const FramesOf& media, double start, double end, const VideoDepthEstimate& estimate, int size, std::string* error) {
    const std::string& path = media.path;
    int64_t mediaSize, modified;
    if (!mediaStamp(path, mediaSize, modified)) {
        if (error) *error = "The file is not there";
        return false;
    }
    VideoDecoder dec;
    if (!dec.open(path, error)) return false;
    if (dec.isStill() || dec.duration() <= 0) {
        if (error) *error = "Steady depth is for video; a still's depth is worked out as it is shown";
        return false;
    }
    const double fps = media.rate(dec.fps());
    const int stride = std::max(1, int(std::lround(fps / 30)));
    const double last = std::max(0.0, dec.duration() - 0.5 / fps);
    double a = std::clamp(std::min(start, end), 0.0, last), z = std::clamp(std::max(start, end), a, last);
    // What was analysed before stays analysed: the file's analysis covers both (one stretch of depth for both).
    {
        QString was;
        int64_t stamp;
        if (auto old = keptFor(path, was, stamp); old && std::fabs(old->frame - 1 / fps) < 1e-9) {
            a = std::clamp(std::min(a, old->start), 0.0, last);
            z = std::clamp(std::max(z, old->start + old->step * (old->count - 1)), a, last);
        }
    }
    const long first = long(std::floor(a * fps + 1e-6)), lastFrame = long(std::floor(z * fps + 1e-6));
    const int count = int(std::max(1L, (lastFrame - first) / stride + 1));
    // Decoded straight to the size the model runs at.
    const int dw = std::max(1, dec.displayWidth()), dh = std::max(1, dec.displayHeight());
    int iw = 0, ih = 0;
    inferenceSize(dw, dh, size, iw, ih);
    Image previous;
    auto frameAt = [&](int i, Image& img) {
        Frame16Ptr f = dec.frameAt(media.frame(double(first + long(i) * stride), fps), iw, ih, true);
        if (f) previous = toImage(*f);
        img = previous;  // (a frame that will not decode keeps the one before)
        return !img.empty();
    };
    QDir().mkpath(QString::fromStdString(videoDepthCacheDirectory()));
    const QString file = keptPath(path);
    static std::atomic<int> runs{0};  // (analyses of one file at once each write their own)
    QFile out(file + QStringLiteral(".%1-%2.part").arg(QCoreApplication::applicationPid()).arg(++runs));
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "Cannot write " + out.fileName().toStdString();
        return false;
    }
    const QByteArray absolute = QFileInfo(QString::fromStdString(path)).absoluteFilePath().toUtf8();
    Kept k;
    k.mediaSize = mediaSize, k.mediaModified = modified;
    k.start = double(first) / fps, k.step = stride / fps, k.frame = 1 / fps, k.count = count;
    k.offsets.assign(size_t(count) + 1, 0);
    auto header = [&] {
        QByteArray h("MDEP", 4);
        writeValue(h, kKeptVersion);
        writeValue(h, k.mediaSize);
        writeValue(h, k.mediaModified);
        writeValue(h, k.start);
        writeValue(h, k.step);
        writeValue(h, k.frame);
        writeValue(h, k.count);
        writeValue(h, k.width);
        writeValue(h, k.height);
        writeValue(h, k.lo);
        writeValue(h, k.hi);
        writeValue(h, uint32_t(absolute.size()));
        h.append(absolute);
        h.append(reinterpret_cast<const char*>(k.offsets.data()), qsizetype(k.offsets.size() * sizeof(uint64_t)));
        return h;
    };
    bool written = out.write(header()) > 0;  // (written again at the end, with the offsets)
    auto sink = [&](int i, const DepthMap& m) {
        k.width = m.width, k.height = m.height;
        k.offsets[size_t(i)] = uint64_t(out.pos());
        const QByteArray blob = packFrame(m);
        written = written && out.write(blob) == qint64(blob.size());
        return written;
    };
    float lo = 0, hi = 1;
    if (!estimate(count, frameAt, sink, lo, hi) || !written) {
        out.close();
        out.remove();
        if (error && error->empty()) *error = "Cannot write " + out.fileName().toStdString();
        return false;
    }
    k.offsets[size_t(count)] = uint64_t(out.pos());
    k.lo = lo, k.hi = hi;
    const QByteArray h = header();
    out.seek(0);
    if (out.write(h) != h.size() || !out.flush()) {
        out.close();
        out.remove();
        if (error) *error = "Cannot write " + out.fileName().toStdString();
        return false;
    }
    out.close();
    // (Windows will not replace a file another thread is reading from: it reads a frame at a time, so try again.)
    bool moved = false;
    for (int tries = 0; tries < 40 && !moved; ++tries) {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        QFile::remove(file);
        moved = QFile::rename(out.fileName(), file);
    }
    if (!moved) {
        out.remove();
        if (error) *error = "Cannot write " + file.toStdString();
        return false;
    }
    // The folder kept under its size (Preferences' "media/depthCacheGb", or $MONTAGE_DEPTH_CACHE_GB; 20 by default): the
    // others longest unchanged removed.
    {
        const qint64 most = qint64(prefs::whole(QStringLiteral("media/depthCacheGb"))) * 1024 * 1024 * 1024;
        QFileInfoList kept = QDir(QString::fromStdString(videoDepthCacheDirectory())).entryInfoList({"*.mdepth"}, QDir::Files, QDir::Time);
        qint64 total = 0;
        for (const QFileInfo& fi : kept) total += fi.size();
        for (qsizetype i = kept.size(); i-- > 0 && total > most;)
            if (kept[i].absoluteFilePath() != QFileInfo(file).absoluteFilePath() && QFile::remove(kept[i].absoluteFilePath())) total -= kept[i].size();
    }
    std::lock_guard lock(gKeptMutex);
    gKept.erase(path);
    gFrames.clear();
    return true;
}

}  // namespace montage
