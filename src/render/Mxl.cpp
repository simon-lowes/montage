#include "render/Mxl.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef MONTAGE_WITH_MXL
#include <mxl/flow.h>
#include <mxl/mxl.h>
#include <mxl/time.h>
#endif

namespace montage::mxl {

std::string defaultDomain() {
#ifdef __linux__
    return "/dev/shm/mxl";
#else
    return QDir::temp().filePath(QStringLiteral("mxl")).toStdString();
#endif
}

std::string newFlowId() { return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower().toStdString(); }

namespace {

QJsonObject flowCommon(const std::string& id, const std::string& label, const char* kind) {
    return QJsonObject{{"id", QString::fromStdString(id)},
                       {"label", QString::fromStdString(label)},
                       {"description", QString::fromStdString(label)},
                       // (the media function's name and the flow's part in it, as MXL asks)
                       {"tags", QJsonObject{{"urn:x-nmos:tag:grouphint/v1.0", QJsonArray{QStringLiteral("Montage:") + kind}}}},
                       {"parents", QJsonArray{}}};
}

}  // namespace

std::string videoFlowDefinition(const std::string& id, const std::string& label, int width, int height, Rational fps, const std::string& colorSpace,
                                Scan scan) {
    QJsonObject o = flowCommon(id, label, "Video");
    o["format"] = "urn:x-nmos:format:video";
    o["media_type"] = "video/v210";
    o["grain_rate"] = QJsonObject{{"numerator", qint64(fps.num)}, {"denominator", qint64(fps.den)}};
    o["frame_width"] = width;
    o["frame_height"] = height;
    o["interlace_mode"] = scan == Scan::UpperFirst ? "interlaced_tff" : scan == Scan::LowerFirst ? "interlaced_bff" : "progressive";
    o["colorspace"] = QString::fromStdString(colorSpace);
    o["components"] = QJsonArray{QJsonObject{{"name", "Y"}, {"width", width}, {"height", height}, {"bit_depth", 10}},
                                 QJsonObject{{"name", "Cb"}, {"width", width / 2}, {"height", height}, {"bit_depth", 10}},
                                 QJsonObject{{"name", "Cr"}, {"width", width / 2}, {"height", height}, {"bit_depth", 10}}};
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

std::string audioFlowDefinition(const std::string& id, const std::string& label, int channels, int rate) {
    QJsonObject o = flowCommon(id, label, "Audio");
    o["format"] = "urn:x-nmos:format:audio";
    o["media_type"] = "audio/float32";
    o["sample_rate"] = QJsonObject{{"numerator", rate}};
    o["channel_count"] = channels;
    o["bit_depth"] = 32;
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

#ifndef MONTAGE_WITH_MXL

bool available(std::string* why) {
    if (why) *why = "This build has no Media eXchange Layer (MXL): build it with scripts/build-mxl.sh and configure with MXL_ROOT";
    return false;
}
uint64_t indexAt(uint64_t, Rational) { return 0; }
uint64_t timeOf(uint64_t, Rational) { return 0; }
uint64_t now() { return 0; }

struct Writer::Impl {};
Writer::Writer() : d_(std::make_unique<Impl>()) {}
Writer::~Writer() = default;
bool Writer::open(const std::string&, const std::string&, std::string* error) { return available(error); }
void Writer::close() {}
bool Writer::isVideo() const { return false; }
bool Writer::writeGrain(uint64_t, const uint8_t*, size_t, std::string* error) { return available(error); }
bool Writer::writeSamples(uint64_t, const float*, int, std::string* error) { return available(error); }
size_t Writer::rowBytes() const { return 0; }
int Writer::grainCount() const { return 0; }
size_t Writer::maxSamples() const { return 0; }

struct Reader::Impl {};
Reader::Reader() : d_(std::make_unique<Impl>()) {}
Reader::~Reader() = default;
bool Reader::open(const std::string&, const std::string&, std::string* error) { return available(error); }
void Reader::close() {}
std::string Reader::definition() const { return {}; }
bool Reader::isVideo() const { return false; }
int Reader::width() const { return 0; }
int Reader::height() const { return 0; }
int Reader::channels() const { return 0; }
Rational Reader::rate() const { return {0, 1}; }
uint64_t Reader::head() const { return 0; }
bool Reader::readGrain(uint64_t, int, std::vector<uint8_t>&, size_t*, std::string* error) { return available(error); }
bool Reader::readSamples(uint64_t, int, int, std::vector<float>&, std::string* error) { return available(error); }

}  // namespace montage::mxl

namespace montage::output {
std::shared_ptr<Backend> makeMxlBackend() { return nullptr; }
}  // namespace montage::output

#else

bool available(std::string* why) {
    mxlVersionType v{};
    if (mxlGetVersion(&v) != MXL_STATUS_OK) {
        if (why) *why = "The Media eXchange Layer library does not answer";
        return false;
    }
    return true;
}

uint64_t indexAt(uint64_t taiNs, Rational rate) {
    const mxlRational r{rate.num, rate.den};
    return mxlTimestampToIndex(&r, taiNs);
}

uint64_t timeOf(uint64_t index, Rational rate) {
    const mxlRational r{rate.num, rate.den};
    return mxlIndexToTimestamp(&r, index);
}

uint64_t now() { return mxlGetTime(); }

namespace {

std::string statusText(mxlStatus s) {
    switch (s) {
        case MXL_STATUS_OK: return "fine";
        case MXL_ERR_FLOW_NOT_FOUND: return "no such flow";
        case MXL_ERR_OUT_OF_RANGE_TOO_LATE: return "it has already gone from the ring";
        case MXL_ERR_OUT_OF_RANGE_TOO_EARLY: return "it has not been written yet";
        case MXL_ERR_TIMEOUT: return "it did not come in time";
        case MXL_ERR_INVALID_ARG: return "MXL refused the call";
        case MXL_ERR_PERMISSION_DENIED: return "permission denied";
        case MXL_ERR_FLOW_INVALID: return "its writer made the flow again";
        case MXL_ERR_UNSUPPORTED_OPERATION: return "MXL cannot do that with this flow";
        default: return "MXL error " + std::to_string(int(s));
    }
}

bool failed(mxlStatus s, const std::string& what, std::string* error) {
    if (error) *error = what + ": " + statusText(s);
    return false;
}

// The domain's folder, made when it is not there (MXL's flows live in it).
bool ensureDomain(const std::string& domain, std::string* error) {
    if (QDir().mkpath(QString::fromStdString(domain))) return true;
    if (error) *error = "Cannot make the MXL domain " + domain;
    return false;
}

}  // namespace

struct Writer::Impl {
    mxlInstance instance = nullptr;
    mxlFlowWriter writer = nullptr;
    mxlFlowConfigInfo config{};
    size_t maxWrite = 0;
    void close() {
        if (writer) mxlReleaseFlowWriter(instance, writer);
        if (instance) mxlDestroyInstance(instance);
        writer = nullptr, instance = nullptr;
        config = {};
        maxWrite = 0;
    }
};

Writer::Writer() : d_(std::make_unique<Impl>()) {}
Writer::~Writer() { close(); }

bool Writer::open(const std::string& domain, const std::string& definition, std::string* error) {
    close();
    if (!ensureDomain(domain, error)) return false;
    Impl& d = *d_;
    d.instance = mxlCreateInstance(domain.c_str(), "");
    if (!d.instance) {
        if (error) *error = "Cannot open the MXL domain " + domain;
        return false;
    }
    bool created = false;
    if (const mxlStatus s = mxlCreateFlowWriter(d.instance, definition.c_str(), nullptr, &d.writer, &d.config, &created); s != MXL_STATUS_OK) {
        d.writer = nullptr;
        d.close();
        return failed(s, "Cannot write the MXL flow", error);
    }
    if (d.config.common.format == MXL_DATA_FORMAT_AUDIO) mxlFlowWriterGetMaxWriteLengthSamples(d.writer, &d.maxWrite);
    return true;
}

void Writer::close() { d_->close(); }
bool Writer::isVideo() const { return d_->writer && d_->config.common.format == MXL_DATA_FORMAT_VIDEO; }
size_t Writer::rowBytes() const { return isVideo() ? d_->config.discrete.sliceSizes[0] : 0; }
int Writer::grainCount() const { return isVideo() ? int(d_->config.discrete.grainCount) : 0; }
size_t Writer::maxSamples() const { return d_->maxWrite; }

bool Writer::writeGrain(uint64_t index, const uint8_t* v210, size_t stride, std::string* error) {
    Impl& d = *d_;
    if (!isVideo()) {
        if (error) *error = "Not a video flow";
        return false;
    }
    mxlGrainInfo info{};
    uint8_t* payload = nullptr;
    if (const mxlStatus s = mxlFlowWriterOpenGrain(d.writer, index, &info, &payload); s != MXL_STATUS_OK) return failed(s, "Cannot open grain " + std::to_string(index), error);
    const size_t row = d.config.discrete.sliceSizes[0];
    const size_t rows = info.totalSlices;
    if (row == 0 || rows * row > info.grainSize) {
        mxlFlowWriterCancelGrain(d.writer);
        if (error) *error = "The flow's grains are not V210 pictures";
        return false;
    }
    for (size_t y = 0; y < rows; ++y) std::memcpy(payload + y * row, v210 + y * stride, std::min(row, stride));
    if (stride < row)
        for (size_t y = 0; y < rows; ++y) std::memset(payload + y * row + stride, 0, row - stride);
    info.validSlices = info.totalSlices;
    info.flags = 0;
    if (const mxlStatus s = mxlFlowWriterCommitGrain(d.writer, &info); s != MXL_STATUS_OK) return failed(s, "Cannot commit grain " + std::to_string(index), error);
    return true;
}

bool Writer::writeSamples(uint64_t endIndex, const float* interleaved, int frames, std::string* error) {
    Impl& d = *d_;
    if (!d.writer || d.config.common.format != MXL_DATA_FORMAT_AUDIO) {
        if (error) *error = "Not a sound flow";
        return false;
    }
    if (frames <= 0) return true;
    const int channels = int(d.config.continuous.channelCount);
    // (a long stretch in parts each as long as MXL takes at once)
    const size_t most = std::max<size_t>(1, d.maxWrite);
    for (int done = 0; done < frames;) {
        const int n = int(std::min<size_t>(most, size_t(frames - done)));
        const uint64_t end = endIndex - uint64_t(frames - done - n);
        mxlMutableWrappedMultiBufferSlice slices{};
        if (const mxlStatus s = mxlFlowWriterOpenSamples(d.writer, end, size_t(n), &slices); s != MXL_STATUS_OK)
            return failed(s, "Cannot open samples up to " + std::to_string(end), error);
        for (int c = 0; c < channels && size_t(c) < slices.count; ++c) {
            int at = 0;
            for (const mxlMutableBufferSlice& f : slices.base.fragments) {
                auto* out = reinterpret_cast<float*>(static_cast<uint8_t*>(f.pointer) + size_t(c) * slices.stride);
                const int count = int(f.size / sizeof(float));
                for (int i = 0; i < count; ++i) out[i] = interleaved[size_t(done + at + i) * size_t(channels) + size_t(c)];
                at += count;
            }
        }
        if (const mxlStatus s = mxlFlowWriterCommitSamples(d.writer); s != MXL_STATUS_OK) return failed(s, "Cannot commit samples", error);
        done += n;
    }
    return true;
}

struct Reader::Impl {
    mxlInstance instance = nullptr;
    mxlFlowReader reader = nullptr;
    mxlFlowConfigInfo config{};
    std::string definition;
    int width = 0, height = 0;
    void close() {
        if (reader) mxlReleaseFlowReader(instance, reader);
        if (instance) mxlDestroyInstance(instance);
        reader = nullptr, instance = nullptr;
        config = {};
        definition.clear();
        width = height = 0;
    }
};

Reader::Reader() : d_(std::make_unique<Impl>()) {}
Reader::~Reader() { close(); }

bool Reader::open(const std::string& domain, const std::string& flowId, std::string* error) {
    close();
    Impl& d = *d_;
    d.instance = mxlCreateInstance(domain.c_str(), "");
    if (!d.instance) {
        if (error) *error = "Cannot open the MXL domain " + domain;
        return false;
    }
    if (const mxlStatus s = mxlCreateFlowReader(d.instance, flowId.c_str(), nullptr, &d.reader); s != MXL_STATUS_OK) {
        d.reader = nullptr;
        d.close();
        return failed(s, "Cannot read MXL flow " + flowId, error);
    }
    mxlFlowReaderGetConfigInfo(d.reader, &d.config);
    size_t size = 0;
    mxlGetFlowDef(d.instance, flowId.c_str(), nullptr, &size);
    if (size > 0) {
        std::string text(size, '\0');
        if (mxlGetFlowDef(d.instance, flowId.c_str(), text.data(), &size) == MXL_STATUS_OK) d.definition = text.c_str();
    }
    const QJsonObject o = QJsonDocument::fromJson(QByteArray::fromStdString(d.definition)).object();
    d.width = o.value("frame_width").toInt();
    d.height = o.value("frame_height").toInt();
    if (d.config.common.format == MXL_DATA_FORMAT_VIDEO && o.value("media_type").toString() != QLatin1String("video/v210")) {
        d.close();
        if (error) *error = "MXL flow " + flowId + " is not 10-bit 4:2:2 (V210) pictures";
        return false;
    }
    if (d.config.common.format != MXL_DATA_FORMAT_VIDEO && d.config.common.format != MXL_DATA_FORMAT_AUDIO) {
        d.close();
        if (error) *error = "MXL flow " + flowId + " holds neither pictures nor sound";
        return false;
    }
    return true;
}

void Reader::close() { d_->close(); }
std::string Reader::definition() const { return d_->definition; }
bool Reader::isVideo() const { return d_->reader && d_->config.common.format == MXL_DATA_FORMAT_VIDEO; }
int Reader::width() const { return d_->width; }
int Reader::height() const { return d_->height; }
int Reader::channels() const { return d_->reader && d_->config.common.format == MXL_DATA_FORMAT_AUDIO ? int(d_->config.continuous.channelCount) : 0; }
Rational Reader::rate() const { return {int(d_->config.common.grainRate.numerator), int(std::max<int64_t>(1, d_->config.common.grainRate.denominator))}; }

uint64_t Reader::head() const {
    if (!d_->reader) return 0;
    mxlFlowRuntimeInfo info{};
    if (mxlFlowReaderGetRuntimeInfo(d_->reader, &info) != MXL_STATUS_OK || info.headIndex == MXL_UNDEFINED_INDEX) return 0;
    return info.headIndex;
}

bool Reader::readGrain(uint64_t index, int timeoutMs, std::vector<uint8_t>& v210, size_t* rowBytes, std::string* error) {
    Impl& d = *d_;
    if (!isVideo()) {
        if (error) *error = "Not a video flow";
        return false;
    }
    mxlGrainInfo info{};
    uint8_t* payload = nullptr;
    if (const mxlStatus s = mxlFlowReaderGetGrain(d.reader, index, uint64_t(std::max(0, timeoutMs)) * 1000000, &info, &payload); s != MXL_STATUS_OK)
        return failed(s, "Grain " + std::to_string(index), error);
    if (info.flags & MXL_GRAIN_FLAG_INVALID) {
        if (error) *error = "Grain " + std::to_string(index) + ": its writer marked it invalid";
        return false;
    }
    v210.assign(payload, payload + info.grainSize);
    if (rowBytes) *rowBytes = d.config.discrete.sliceSizes[0];
    return true;
}

bool Reader::readSamples(uint64_t endIndex, int frames, int timeoutMs, std::vector<float>& interleaved, std::string* error) {
    Impl& d = *d_;
    const int channels = this->channels();
    if (channels <= 0) {
        if (error) *error = "Not a sound flow";
        return false;
    }
    mxlWrappedMultiBufferSlice slices{};
    if (const mxlStatus s = mxlFlowReaderGetSamples(d.reader, endIndex, size_t(std::max(0, frames)), uint64_t(std::max(0, timeoutMs)) * 1000000, &slices); s != MXL_STATUS_OK)
        return failed(s, "Samples up to " + std::to_string(endIndex), error);
    interleaved.assign(size_t(frames) * size_t(channels), 0.0f);
    for (int c = 0; c < channels && size_t(c) < slices.count; ++c) {
        int at = 0;
        for (const mxlBufferSlice& f : slices.base.fragments) {
            const auto* in = reinterpret_cast<const float*>(static_cast<const uint8_t*>(f.pointer) + size_t(c) * slices.stride);
            const int count = int(f.size / sizeof(float));
            for (int i = 0; i < count && at + i < frames; ++i) interleaved[size_t(at + i) * size_t(channels) + size_t(c)] = in[i];
            at += count;
        }
    }
    return true;
}

}  // namespace montage::mxl

namespace montage::output {

namespace {

// The program as two MXL flows in a domain: its pictures (V210) and its sound (float), each grain written at the
// index of when it is due by the computer's clock, so other programs read it in step.
class MxlBackend final : public Backend {
public:
    std::string name() const override { return "MXL"; }
    bool available(std::string* why) override { return mxl::available(why); }
    std::vector<Device> devices() override {
        Device d;
        const char* env = std::getenv("MONTAGE_MXL_DOMAIN");
        d.id = env && *env ? env : mxl::defaultDomain();
        d.name = "MXL (" + d.id + ")";
        d.formats = {PixelFormat::V210};
        d.audioChannels = {2, 8, 16};
        d.audioRates = {48000};
        return {d};
    }
    bool open(const Device& device, const Mode& mode, const Signal& signal, int audioChannels, int audioRate, std::string* error) override {
        close();
        if (signal.format != PixelFormat::V210) {
            if (error) *error = "MXL carries 10-bit 4:2:2 pictures (V210)";
            return false;
        }
        // (MXL's interlaced flows: 25 and 29.97 frames a second, each frame two grains)
        if (mode.interlaced && !(mode.fps == Rational{25, 1} || mode.fps == Rational{30000, 1001})) {
            if (error) *error = "MXL carries interlaced pictures at 25 and 29.97 frames a second only";
            return false;
        }
        if (mode.interlaced && mode.height % 2) {
            if (error) *error = "An interlaced picture's rows must be even in number";
            return false;
        }
        std::lock_guard lock(m_);
        mode_ = mode;
        const std::string colour = signal.bt2020 ? "BT2020" : "BT709";
        const mxl::Scan scan = !mode.interlaced ? mxl::Scan::Progressive : mode.lowerFirst ? mxl::Scan::LowerFirst : mxl::Scan::UpperFirst;
        videoId_ = mxl::newFlowId();
        videoDef_ = mxl::videoFlowDefinition(videoId_, "Montage Program Video", mode.width, mode.height, mode.fps, colour, scan);
        if (!video_.open(device.id, videoDef_, error)) return false;
        audioDef_.clear();
        channels_ = audioChannels;
        if (audioChannels > 0) {
            if (audioRate != 48000) {
                video_.close();
                if (error) *error = "MXL's sound here is at 48 kHz";
                return false;
            }
            audioId_ = mxl::newFlowId();
            audioDef_ = mxl::audioFlowDefinition(audioId_, "Montage Program Audio", audioChannels);
            if (!audio_.open(device.id, audioDef_, error)) {
                video_.close();
                return false;
            }
        }
        started_ = false;
        stop_ = false;
        return true;
    }
    bool send(const VideoFrame& frame, const Audio& audio) override {
        uint64_t index = 0, due = 0;
        {
            std::lock_guard lock(m_);
            // (an interlaced flow's grains its fields, at twice the frame rate: a frame's first at an even index)
            const Rational rate = mode_.interlaced ? Rational{mode_.fps.num * 2, mode_.fps.den} : mode_.fps;
            if (!started_) {
                // (the first picture at the grain now due; the sound from the same instant)
                index_ = mxl::indexAt(mxl::now(), rate);
                if (mode_.interlaced) index_ += index_ & 1;
                sample_ = mxl::indexAt(mxl::timeOf(index_, rate), {48000, 1});
                started_ = true;
            }
            std::string why;
            if (!mode_.interlaced) {
                index = index_++;
                if (!video_.writeGrain(index, frame.data, frame.stride, &why)) {
                    error_ = why;
                    return false;
                }
            } else {
                // (the field first in time first: the odd rows of a lower-first frame)
                for (int f = 0; f < 2; ++f) {
                    const size_t row = size_t(f == 0 ? mode_.lowerFirst : !mode_.lowerFirst);
                    index = index_++;
                    if (!video_.writeGrain(index, frame.data + row * frame.stride, frame.stride * 2, &why)) {
                        error_ = why;
                        return false;
                    }
                }
            }
            due = mxl::timeOf(index_, rate);
            if (channels_ > 0 && audio.frames > 0 && audio.channels == channels_) {
                sample_ += uint64_t(audio.frames);
                if (!audio_.writeSamples(sample_, audio.samples, audio.frames, &why)) {
                    error_ = why;
                    return false;
                }
            }
        }
        // (until the next grain is due, unless woken)
        while (!stop_) {
            const uint64_t t = mxl::now();
            if (t >= due) break;
            std::this_thread::sleep_for(std::chrono::nanoseconds(std::min<uint64_t>(due - t, 5000000)));
        }
        return true;
    }
    void close() override {
        std::lock_guard lock(m_);
        video_.close();
        audio_.close();
        started_ = false;
    }
    void wake() override { stop_ = true; }
    std::map<std::string, std::string> sdp() override {
        std::lock_guard lock(m_);
        std::map<std::string, std::string> out;
        if (video_.isVideo()) out["video"] = videoDef_;
        if (!audioDef_.empty()) out["audio"] = audioDef_;
        return out;
    }

private:
    std::mutex m_;
    Mode mode_;
    mxl::Writer video_, audio_;
    std::string videoId_, audioId_, videoDef_, audioDef_, error_;
    int channels_ = 0;
    bool started_ = false;
    uint64_t index_ = 0, sample_ = 0;
    std::atomic<bool> stop_{false};
};

}  // namespace

std::shared_ptr<Backend> makeMxlBackend() { return std::make_shared<MxlBackend>(); }

}  // namespace montage::output

#endif
