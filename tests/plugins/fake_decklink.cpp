// A stand-in for Blackmagic's Desktop Video driver, for the reference output and capture tests: one card, "DeckLink
// Stand-in", with an output and an input, made as the driver makes its cards (an iterator from
// CreateDeckLinkIteratorInstance_0004 on Linux and macOS; on Windows its COM class, which fake_decklink_register
// registers for the user). Its output shows the frames scheduled on it at its mode's rate and keeps what they held; its
// input sends a test picture (v210 or UYVY) with RP 188 time code and 32-bit sound, at the signal fake_decklink_signal
// sets, finding the signal's format where asked to. fake_decklink_info gives what it kept. Five modes: 1080p25,
// 1080i50, 720p50, PAL and NTSC.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "DeckLinkAPI.h"

#ifndef STDMETHODCALLTYPE
#define STDMETHODCALLTYPE
#endif

#ifdef _WIN32
#define FAKE_EXPORT extern "C" __declspec(dllexport)
using DlString = BSTR;
using DlBool = BOOL;
static DlString makeString(const char* s) {
    std::wstring w;
    for (const char* p = s; *p; ++p) w += wchar_t(static_cast<unsigned char>(*p));
    return SysAllocString(w.c_str());
}
static const IID kIidUnknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const IID kIidClassFactory = {0x00000001, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
using DlIid = IID;
#else
#define FAKE_EXPORT extern "C" __attribute__((visibility("default")))
using DlIid = REFIID;
static const REFIID kIidUnknown = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
#ifdef __APPLE__
using DlString = CFStringRef;
using DlBool = bool;
static DlString makeString(const char* s) { return CFStringCreateWithCString(nullptr, s, kCFStringEncodingUTF8); }
#else
using DlString = const char*;
using DlBool = bool;
static DlString makeString(const char* s) { return strdup(s); }
#endif
#endif

namespace {

bool same(const DlIid& a, const DlIid& b) { return std::memcmp(&a, &b, 16) == 0; }

using Clock = std::chrono::steady_clock;

// A COM object counting its references, deleted with its last.
template <typename... I>
class Unknown : public I... {
public:
    virtual ~Unknown() = default;
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs_;
        if (n == 0) delete this;
        return n;
    }

private:
    std::atomic<ULONG> refs_{1};
};

struct ModeInfo {
    BMDDisplayMode id;
    const char* name;
    long width, height;
    BMDTimeValue duration;
    BMDTimeScale scale;
    BMDFieldDominance field;
};
const ModeInfo kModes[] = {
    {bmdModeHD1080p25, "1080p25", 1920, 1080, 1000, 25000, bmdProgressiveFrame},
    {bmdModeHD1080i50, "1080i50", 1920, 1080, 1000, 25000, bmdUpperFieldFirst},
    {bmdModeHD720p50, "720p50", 1280, 720, 1000, 50000, bmdProgressiveFrame},
    {bmdModePAL, "PAL", 720, 576, 1000, 25000, bmdUpperFieldFirst},
    {bmdModeNTSC, "NTSC", 720, 486, 1001, 30000, bmdLowerFieldFirst},
};
const ModeInfo* modeInfo(BMDDisplayMode id) {
    for (const ModeInfo& m : kModes)
        if (m.id == id) return &m;
    return nullptr;
}
const ModeInfo* modeNamed(const char* name) {
    for (const ModeInfo& m : kModes)
        if (std::strcmp(m.name, name) == 0) return &m;
    return nullptr;
}
long rowBytesOf(BMDPixelFormat f, long width) { return f == bmdFormat10BitYUV ? (width + 47) / 48 * 128 : width * 2; }

// What the card kept, and the input's signal.
struct Log {
    std::mutex m;
    std::string outMode, outFormat;
    int outEnables = 0;
    int shown = 0, late = 0, flushed = 0;
    long rowBytes = 0;
    uint8_t first[8] = {}, middle[8] = {};
    std::string tcFirst, tcLast;
    bool tcDrop = false;
    int64_t eotf = -1, space = -1;
    double maxLuminance = -1;
    std::vector<double> shownAt;  // seconds since the first shown
    Clock::time_point firstShown;
    int audioChannels = 0;
    int64_t audioFrames = 0;
    double a0 = 0, a1 = 0;
    // the input
    const ModeInfo* signal = &kModes[3];
    bool signalTen = true;
    int lose = 0;  // frames still to come without it
    std::string inMode, inFormat;
    bool inDetect = false;
    int formatChanges = 0, delivered = 0, noSignal = 0;
    int inChannels = 0;
    int modeLists = 0;  // times the card was asked for its input's modes
} g;

std::string tcText(int h, int m, int s, int f) {
    char b[32];
    std::snprintf(b, sizeof b, "%02d:%02d:%02d:%02d", h, m, s, f);
    return b;
}

class Timecode final : public Unknown<IDeckLinkTimecode> {
public:
    Timecode(uint8_t h, uint8_t m, uint8_t s, uint8_t f, BMDTimecodeFlags flags) : h_(h), m_(m), s_(s), f_(f), flags_(flags) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override {
        if (same(iid, IID_IDeckLinkTimecode) || same(iid, kIidUnknown)) {
            AddRef();
            *out = static_cast<IDeckLinkTimecode*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    BMDTimecodeBCD STDMETHODCALLTYPE GetBCD() override {
        auto bcd = [](unsigned v) { return (v / 10) << 4 | (v % 10); };
        return BMDTimecodeBCD(bcd(f_) | bcd(s_) << 8 | bcd(m_) << 16 | bcd(h_) << 24);
    }
    HRESULT STDMETHODCALLTYPE GetComponents(uint8_t* h, uint8_t* m, uint8_t* s, uint8_t* f) override {
        *h = h_, *m = m_, *s = s_, *f = f_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetString(DlString* out) override {
        *out = makeString(tcText(h_, m_, s_, f_).c_str());
        return S_OK;
    }
    BMDTimecodeFlags STDMETHODCALLTYPE GetFlags() override { return flags_; }
    HRESULT STDMETHODCALLTYPE GetTimecodeUserBits(BMDTimecodeUserBits* bits) override {
        *bits = 0;
        return S_OK;
    }

private:
    uint8_t h_, m_, s_, f_;
    BMDTimecodeFlags flags_;
};

class DisplayMode final : public Unknown<IDeckLinkDisplayMode> {
public:
    explicit DisplayMode(const ModeInfo& m) : m_(m) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override {
        if (same(iid, IID_IDeckLinkDisplayMode) || same(iid, kIidUnknown)) {
            AddRef();
            *out = static_cast<IDeckLinkDisplayMode*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetName(DlString* name) override {
        *name = makeString(m_.name);
        return S_OK;
    }
    BMDDisplayMode STDMETHODCALLTYPE GetDisplayMode() override { return m_.id; }
    long STDMETHODCALLTYPE GetWidth() override { return m_.width; }
    long STDMETHODCALLTYPE GetHeight() override { return m_.height; }
    HRESULT STDMETHODCALLTYPE GetFrameRate(BMDTimeValue* duration, BMDTimeScale* scale) override {
        *duration = m_.duration, *scale = m_.scale;
        return S_OK;
    }
    BMDFieldDominance STDMETHODCALLTYPE GetFieldDominance() override { return m_.field; }
    BMDDisplayModeFlags STDMETHODCALLTYPE GetFlags() override { return m_.height > 576 ? bmdDisplayModeColorspaceRec709 : bmdDisplayModeColorspaceRec601; }

private:
    const ModeInfo& m_;
};

class ModeIterator final : public Unknown<IDeckLinkDisplayModeIterator> {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, LPVOID* out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Next(IDeckLinkDisplayMode** mode) override {
        if (at_ >= sizeof kModes / sizeof kModes[0]) {
            *mode = nullptr;
            return S_FALSE;
        }
        *mode = new DisplayMode(kModes[at_++]);
        return S_OK;
    }

private:
    size_t at_ = 0;
};

// A frame of the output's, or one the input made.
class Frame : public Unknown<IDeckLinkMutableVideoFrame, IDeckLinkVideoInputFrame> {
public:
    Frame(long w, long h, long rowBytes, BMDPixelFormat f, BMDFrameFlags flags)
        : bytes_(size_t(rowBytes) * size_t(h)), w_(w), h_(h), row_(rowBytes), format_(f), flags_(flags) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override {
        if (same(iid, IID_IDeckLinkVideoFrame) || same(iid, IID_IDeckLinkMutableVideoFrame) || same(iid, kIidUnknown))
            *out = static_cast<IDeckLinkMutableVideoFrame*>(this);
        else if (same(iid, IID_IDeckLinkVideoInputFrame))
            *out = static_cast<IDeckLinkVideoInputFrame*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    long STDMETHODCALLTYPE GetWidth() override { return w_; }
    long STDMETHODCALLTYPE GetHeight() override { return h_; }
    long STDMETHODCALLTYPE GetRowBytes() override { return row_; }
    BMDPixelFormat STDMETHODCALLTYPE GetPixelFormat() override { return format_; }
    BMDFrameFlags STDMETHODCALLTYPE GetFlags() override { return flags_; }
    HRESULT STDMETHODCALLTYPE GetBytes(void** buffer) override {
        *buffer = bytes_.data();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTimecode(BMDTimecodeFormat, IDeckLinkTimecode** tc) override {
        if (!hasTc_) {
            *tc = nullptr;
            return S_FALSE;
        }
        *tc = new Timecode(tc_[0], tc_[1], tc_[2], tc_[3], tcFlags_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAncillaryData(IDeckLinkVideoFrameAncillary** anc) override {
        *anc = nullptr;
        return E_NOTIMPL;
    }
    // IDeckLinkMutableVideoFrame
    HRESULT STDMETHODCALLTYPE SetFlags(BMDFrameFlags flags) override {
        flags_ = flags;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTimecode(BMDTimecodeFormat, IDeckLinkTimecode* tc) override {
        if (!tc) return E_INVALIDARG;
        tc->GetComponents(&tc_[0], &tc_[1], &tc_[2], &tc_[3]);
        tcFlags_ = tc->GetFlags();
        hasTc_ = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTimecodeFromComponents(BMDTimecodeFormat, uint8_t h, uint8_t m, uint8_t s, uint8_t f, BMDTimecodeFlags flags) override {
        tc_[0] = h, tc_[1] = m, tc_[2] = s, tc_[3] = f;
        tcFlags_ = flags;
        hasTc_ = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetAncillaryData(IDeckLinkVideoFrameAncillary*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetTimecodeUserBits(BMDTimecodeFormat, BMDTimecodeUserBits) override { return S_OK; }
    // IDeckLinkVideoInputFrame
    HRESULT STDMETHODCALLTYPE GetStreamTime(BMDTimeValue* time, BMDTimeValue* duration, BMDTimeScale scale) override {
        *time = at_ * scale / scale_;
        *duration = duration_ * scale / scale_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetHardwareReferenceTimestamp(BMDTimeScale scale, BMDTimeValue* time, BMDTimeValue* duration) override {
        return GetStreamTime(time, duration, scale);
    }

    std::vector<uint8_t> bytes_;
    BMDTimeValue at_ = 0, duration_ = 1;
    BMDTimeScale scale_ = 1;

private:
    long w_, h_, row_;
    BMDPixelFormat format_;
    BMDFrameFlags flags_;
    bool hasTc_ = false;
    uint8_t tc_[4] = {};
    BMDTimecodeFlags tcFlags_ = bmdTimecodeFlagDefault;
};

class AudioPacket final : public Unknown<IDeckLinkAudioInputPacket> {
public:
    AudioPacket(long frames, int channels, BMDTimeValue at) : frames_(frames), at_(at), pcm_(size_t(frames) * size_t(channels)) {
        // (each channel a constant: channel c at (c + 1) / 128 of full scale)
        for (long i = 0; i < frames; ++i)
            for (int c = 0; c < channels; ++c) pcm_[size_t(i) * size_t(channels) + size_t(c)] = int32_t(c + 1) << 24;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, LPVOID* out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    long STDMETHODCALLTYPE GetSampleFrameCount() override { return frames_; }
    HRESULT STDMETHODCALLTYPE GetBytes(void** buffer) override {
        *buffer = pcm_.data();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPacketTime(BMDTimeValue* time, BMDTimeScale scale) override {
        *time = at_ * scale / 48000;
        return S_OK;
    }

private:
    long frames_;
    BMDTimeValue at_;
    std::vector<int32_t> pcm_;
};

// The test picture's samples (Cb Y Cr Y ... at 10 bits) for row y of frame n.
uint16_t testSample(int i, int y, int64_t n) {
    if (i % 2) return uint16_t(64 + (i / 2 + y) % 877);
    return i % 4 == 0 ? uint16_t(512 + n % 64) : uint16_t(448);
}

class Output final : public IDeckLinkOutput {
public:
    explicit Output(IUnknown* owner) : owner_(owner) {}
    ~Output() { stopPlayback(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override { return owner_->QueryInterface(iid, out); }
    ULONG STDMETHODCALLTYPE AddRef() override { return owner_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return owner_->Release(); }

    HRESULT STDMETHODCALLTYPE DoesSupportVideoMode(BMDVideoConnection, BMDDisplayMode mode, BMDPixelFormat format, BMDVideoOutputConversionMode,
                                                   BMDSupportedVideoModeFlags, BMDDisplayMode* actual, DlBool* supported) override {
        const bool ok = modeInfo(mode) && (format == bmdFormat10BitYUV || format == bmdFormat8BitYUV);
        if (actual) *actual = mode;
        *supported = ok;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(BMDDisplayMode mode, IDeckLinkDisplayMode** out) override {
        const ModeInfo* m = modeInfo(mode);
        *out = m ? new DisplayMode(*m) : nullptr;
        return m ? S_OK : E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayModeIterator(IDeckLinkDisplayModeIterator** it) override {
        *it = new ModeIterator;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetScreenPreviewCallback(IDeckLinkScreenPreviewCallback*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnableVideoOutput(BMDDisplayMode mode, BMDVideoOutputFlags) override {
        std::lock_guard lock(m_);
        if (mode_ || !modeInfo(mode)) return E_FAIL;
        mode_ = modeInfo(mode);
        std::lock_guard l(g.m);
        g.outMode = mode_->name;
        ++g.outEnables;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DisableVideoOutput() override {
        stopPlayback();
        std::lock_guard lock(m_);
        mode_ = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetVideoOutputFrameMemoryAllocator(IDeckLinkMemoryAllocator*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateVideoFrame(int32_t w, int32_t h, int32_t rowBytes, BMDPixelFormat format, BMDFrameFlags flags,
                                               IDeckLinkMutableVideoFrame** out) override {
        if (w <= 0 || h <= 0 || rowBytes < rowBytesOf(format, w)) return E_INVALIDARG;
        *out = new Frame(w, h, rowBytes, format, flags);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateAncillaryData(BMDPixelFormat, IDeckLinkVideoFrameAncillary**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DisplayVideoFrameSync(IDeckLinkVideoFrame*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ScheduleVideoFrame(IDeckLinkVideoFrame* f, BMDTimeValue time, BMDTimeValue duration, BMDTimeScale scale) override {
        std::lock_guard lock(m_);
        if (!mode_ || !f || scale <= 0) return E_FAIL;
        f->AddRef();
        queue_.push_back({f, time * 1000000 / scale, duration});
        std::sort(queue_.begin(), queue_.end(), [](const Scheduled& a, const Scheduled& b) { return a.at < b.at; });
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetScheduledFrameCompletionCallback(IDeckLinkVideoOutputCallback* cb) override {
        std::lock_guard lock(m_);
        callback_ = cb;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBufferedVideoFrameCount(uint32_t* n) override {
        std::lock_guard lock(m_);
        *n = uint32_t(queue_.size());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnableAudioOutput(BMDAudioSampleRate rate, BMDAudioSampleType type, uint32_t channels, BMDAudioOutputStreamType) override {
        if (rate != bmdAudioSampleRate48kHz || type != bmdAudioSampleType32bitInteger || !(channels == 2 || channels == 8 || channels == 16)) return E_INVALIDARG;
        std::lock_guard l(g.m);
        g.audioChannels = int(channels);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DisableAudioOutput() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE WriteAudioSamplesSync(void*, uint32_t, uint32_t*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BeginAudioPreroll() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EndAudioPreroll() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ScheduleAudioSamples(void* buffer, uint32_t frames, BMDTimeValue, BMDTimeScale, uint32_t* written) override {
        std::lock_guard l(g.m);
        if (!buffer || g.audioChannels <= 0) return E_FAIL;
        const auto* p = static_cast<const int32_t*>(buffer);
        // (the first sound that is not silence: a parked output sends silence first)
        if (g.a0 == 0 && g.a1 == 0 && frames > 0) g.a0 = p[0] / 2147483648.0, g.a1 = g.audioChannels > 1 ? p[1] / 2147483648.0 : 0;
        g.audioFrames += frames;
        if (written) *written = frames;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBufferedAudioSampleFrameCount(uint32_t* n) override {
        *n = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FlushBufferedAudioSamples() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetAudioCallback(IDeckLinkAudioOutputCallback*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE StartScheduledPlayback(BMDTimeValue, BMDTimeScale, double) override {
        std::lock_guard lock(m_);
        if (!mode_ || playing_) return E_FAIL;
        playing_ = true;
        thread_ = std::thread([this] { play(); });
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StopScheduledPlayback(BMDTimeValue, BMDTimeValue* actual, BMDTimeScale) override {
        stopPlayback();
        if (actual) *actual = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsScheduledPlaybackRunning(DlBool* active) override {
        std::lock_guard lock(m_);
        *active = playing_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetScheduledStreamTime(BMDTimeScale, BMDTimeValue* time, double* speed) override {
        *time = 0;
        if (speed) *speed = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetReferenceStatus(BMDReferenceStatus* status) override {
        *status = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetHardwareReferenceClock(BMDTimeScale, BMDTimeValue*, BMDTimeValue*, BMDTimeValue*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameCompletionReferenceTimestamp(IDeckLinkVideoFrame*, BMDTimeScale, BMDTimeValue*) override { return E_NOTIMPL; }

private:
    struct Scheduled {
        IDeckLinkVideoFrame* frame;
        int64_t at;  // µs
        BMDTimeValue duration;
    };

    // Shows a frame each frame's time, from the first scheduled; one not there in time is late (the one after is shown
    // in its place).
    void play() {
        const ModeInfo* mode = nullptr;
        {
            std::lock_guard lock(m_);
            mode = mode_;
        }
        const auto period = std::chrono::microseconds(mode->duration * 1000000 / mode->scale);
        auto next = Clock::now();
        for (;;) {
            next += period;
            std::unique_lock lock(m_);
            if (cv_.wait_until(lock, next, [&] { return !playing_; })) break;
            if (queue_.empty()) {
                std::lock_guard l(g.m);
                if (g.shown > 0) ++g.late;
                continue;
            }
            Scheduled s = queue_.front();
            queue_.pop_front();
            IDeckLinkVideoOutputCallback* cb = callback_;
            lock.unlock();
            show(s.frame);
            if (cb) cb->ScheduledFrameCompleted(s.frame, bmdOutputFrameCompleted);
            s.frame->Release();
        }
    }

    void show(IDeckLinkVideoFrame* f) {
        std::lock_guard l(g.m);
        const auto now = Clock::now();
        if (g.shown == 0) g.firstShown = now;
        g.shownAt.push_back(std::chrono::duration<double>(now - g.firstShown).count());
        ++g.shown;
        g.outFormat = f->GetPixelFormat() == bmdFormat10BitYUV ? "v210" : "2vuy";
        g.rowBytes = f->GetRowBytes();
        void* bytes = nullptr;
        if (f->GetBytes(&bytes) == S_OK && bytes) {
            const auto* b = static_cast<const uint8_t*>(bytes);
            std::memcpy(g.first, b, 8);
            std::memcpy(g.middle, b + size_t(f->GetHeight() / 2) * size_t(f->GetRowBytes()) + size_t(f->GetRowBytes() / 2) / 16 * 16, 8);
        }
        IDeckLinkTimecode* tc = nullptr;
        if (f->GetTimecode(bmdTimecodeRP188Any, &tc) == S_OK && tc) {
            uint8_t h, m, s, fr;
            tc->GetComponents(&h, &m, &s, &fr);
            (g.tcFirst.empty() ? g.tcFirst : g.tcLast) = tcText(h, m, s, fr);
            g.tcDrop = (tc->GetFlags() & bmdTimecodeIsDropFrame) != 0;
            tc->Release();
        }
        void* meta = nullptr;
        if ((f->GetFlags() & bmdFrameContainsHDRMetadata) && f->QueryInterface(IID_IDeckLinkVideoFrameMetadataExtensions, &meta) == S_OK && meta) {
            auto* m = static_cast<IDeckLinkVideoFrameMetadataExtensions*>(meta);
            m->GetInt(bmdDeckLinkFrameMetadataHDRElectroOpticalTransferFunc, &g.eotf);
            m->GetInt(bmdDeckLinkFrameMetadataColorspace, &g.space);
            if (m->GetFloat(bmdDeckLinkFrameMetadataHDRMaxDisplayMasteringLuminance, &g.maxLuminance) != S_OK) g.maxLuminance = -1;
            m->Release();
        } else {
            g.eotf = 0;
        }
    }

    void stopPlayback() {
        std::deque<Scheduled> left;
        IDeckLinkVideoOutputCallback* cb = nullptr;
        {
            std::lock_guard lock(m_);
            playing_ = false;
            cv_.notify_all();
        }
        if (thread_.joinable()) thread_.join();
        {
            std::lock_guard lock(m_);
            left.swap(queue_);
            cb = callback_;
        }
        for (Scheduled& s : left) {
            if (cb) cb->ScheduledFrameCompleted(s.frame, bmdOutputFrameFlushed);
            s.frame->Release();
            std::lock_guard l(g.m);
            ++g.flushed;
        }
        if (cb) cb->ScheduledPlaybackHasStopped();
    }

    IUnknown* owner_;
    std::mutex m_;
    std::condition_variable cv_;
    const ModeInfo* mode_ = nullptr;
    std::deque<Scheduled> queue_;
    IDeckLinkVideoOutputCallback* callback_ = nullptr;
    bool playing_ = false;
    std::thread thread_;
};

class Input final : public IDeckLinkInput {
public:
    explicit Input(IUnknown* owner) : owner_(owner) {}
    ~Input() { stopThread(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override { return owner_->QueryInterface(iid, out); }
    ULONG STDMETHODCALLTYPE AddRef() override { return owner_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return owner_->Release(); }

    HRESULT STDMETHODCALLTYPE DoesSupportVideoMode(BMDVideoConnection, BMDDisplayMode mode, BMDPixelFormat format, BMDVideoInputConversionMode,
                                                   BMDSupportedVideoModeFlags, BMDDisplayMode* actual, DlBool* supported) override {
        if (actual) *actual = mode;
        *supported = modeInfo(mode) && (format == bmdFormat10BitYUV || format == bmdFormat8BitYUV);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(BMDDisplayMode mode, IDeckLinkDisplayMode** out) override {
        const ModeInfo* m = modeInfo(mode);
        *out = m ? new DisplayMode(*m) : nullptr;
        return m ? S_OK : E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayModeIterator(IDeckLinkDisplayModeIterator** it) override {
        {
            std::lock_guard l(g.m);
            ++g.modeLists;
        }
        *it = new ModeIterator;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetScreenPreviewCallback(IDeckLinkScreenPreviewCallback*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnableVideoInput(BMDDisplayMode mode, BMDPixelFormat format, BMDVideoInputFlags flags) override {
        const ModeInfo* m = modeInfo(mode);
        if (!m || !(format == bmdFormat10BitYUV || format == bmdFormat8BitYUV)) return E_INVALIDARG;
        std::lock_guard lock(m_);
        mode_ = m, format_ = format, detect_ = flags & bmdVideoInputEnableFormatDetection;
        told_ = false;
        std::lock_guard l(g.m);
        g.inMode = m->name;
        g.inFormat = format == bmdFormat10BitYUV ? "v210" : "2vuy";
        g.inDetect = detect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DisableVideoInput() override {
        std::lock_guard lock(m_);
        mode_ = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAvailableVideoFrameCount(uint32_t* n) override {
        *n = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetVideoInputFrameMemoryAllocator(IDeckLinkMemoryAllocator*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnableAudioInput(BMDAudioSampleRate rate, BMDAudioSampleType type, uint32_t channels) override {
        if (rate != bmdAudioSampleRate48kHz || type != bmdAudioSampleType32bitInteger || !(channels == 2 || channels == 8 || channels == 16)) return E_INVALIDARG;
        std::lock_guard lock(m_);
        channels_ = int(channels);
        std::lock_guard l(g.m);
        g.inChannels = channels_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DisableAudioInput() override {
        std::lock_guard lock(m_);
        channels_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAvailableAudioSampleFrameCount(uint32_t* n) override {
        *n = 0;
        return S_OK;
    }
    // (paused and started again from the callback, as a format change does: the thread runs on)
    HRESULT STDMETHODCALLTYPE StartStreams() override {
        std::lock_guard lock(m_);
        if (!mode_) return E_FAIL;
        running_ = true;
        if (!thread_.joinable()) {
            quit_ = false;
            thread_ = std::thread([this] { run(); });
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StopStreams() override {
        stopThread();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PauseStreams() override {
        std::lock_guard lock(m_);
        running_ = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FlushStreams() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCallback(IDeckLinkInputCallback* cb) override {
        std::lock_guard lock(m_);
        callback_ = cb;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetHardwareReferenceClock(BMDTimeScale, BMDTimeValue*, BMDTimeValue*, BMDTimeValue*) override { return E_NOTIMPL; }

private:
    void stopThread() {
        {
            std::lock_guard lock(m_);
            quit_ = true;
            running_ = false;
            cv_.notify_all();
        }
        if (thread_.joinable()) thread_.join();
    }

    // A frame each frame's time of the enabled mode: the test picture, its time code from 10:00:00:00 and its sound.
    // A signal of another format comes as frames with no input source, or, where the format is found, as a change of
    // format told first.
    void run() {
        auto next = Clock::now();
        int64_t n = 0;  // frames of the signal sent
        int64_t audioAt = 0;
        for (;;) {
            std::unique_lock lock(m_);
            const ModeInfo* mode = mode_;
            const auto period = std::chrono::microseconds(mode ? mode->duration * 1000000 / mode->scale : 40000);
            next += period;
            if (cv_.wait_until(lock, next, [&] { return quit_; })) break;
            if (!running_ || !mode || !callback_) continue;
            IDeckLinkInputCallback* cb = callback_;
            const BMDPixelFormat format = format_;
            const int channels = channels_;
            const bool detect = detect_;
            const ModeInfo* signal;
            bool signalTen, lost;
            {
                std::lock_guard l(g.m);
                signal = g.signal;
                signalTen = g.signalTen;
                lost = g.lose > 0;
                if (lost) --g.lose;
            }
            const bool matches = signal == mode && !lost;
            const bool depthMatches = (format == bmdFormat10BitYUV) == signalTen;
            if (signal && !lost && (!matches || !depthMatches) && detect && !told_) {
                told_ = true;
                lock.unlock();
                {
                    std::lock_guard l(g.m);
                    ++g.formatChanges;
                }
                DisplayMode* dm = new DisplayMode(*signal);
                const BMDVideoInputFormatChangedEvents events = matches ? bmdVideoInputColorspaceChanged : bmdVideoInputDisplayModeChanged;
                cb->VideoInputFormatChanged(events, dm, bmdDetectedVideoInputYCbCr422 | (signalTen ? bmdDetectedVideoInput10BitDepth : bmdDetectedVideoInput8BitDepth));
                dm->Release();
                continue;
            }
            lock.unlock();
            const long frames = long(48000 * mode->duration / mode->scale);
            AudioPacket* sound = channels > 0 ? new AudioPacket(frames, channels, audioAt) : nullptr;
            audioAt += frames;
            Frame* f = nullptr;
            if (!matches) {
                f = new Frame(mode->width, mode->height, rowBytesOf(format, mode->width), format, bmdFrameHasNoInputSource);
                ++n;  // (the card's clock runs on)
                std::lock_guard l(g.m);
                ++g.noSignal;
            } else {
                f = new Frame(mode->width, mode->height, rowBytesOf(format, mode->width), format, bmdFrameFlagDefault);
                paint(*f, format, n);
                // (RP 188: above 30 frames a second, frame pairs counted, the second of each marked)
                const int64_t rate = (mode->scale + mode->duration / 2) / mode->duration;
                const bool pairs = rate > 30;
                const int64_t count = pairs ? n / 2 : n, per = pairs ? rate / 2 : rate;
                const int64_t secs = 36000 + count / per;
                f->SetTimecodeFromComponents(bmdTimecodeRP188Any, uint8_t(secs / 3600 % 24), uint8_t(secs / 60 % 60), uint8_t(secs % 60), uint8_t(count % per),
                                             pairs && n % 2 ? bmdTimecodeFieldMark : bmdTimecodeFlagDefault);
                f->at_ = n * mode->duration;
                f->duration_ = mode->duration;
                f->scale_ = mode->scale;
                ++n;
                std::lock_guard l(g.m);
                ++g.delivered;
            }
            cb->VideoInputFrameArrived(static_cast<IDeckLinkVideoInputFrame*>(f), sound);
            f->Release();
            if (sound) sound->Release();
        }
    }

    static void paint(Frame& f, BMDPixelFormat format, int64_t n) {
        const long w = f.GetWidth(), h = f.GetHeight(), stride = f.GetRowBytes();
        const int samples = int(w) * 2;
        for (long y = 0; y < h; ++y) {
            uint8_t* row = f.bytes_.data() + size_t(y) * size_t(stride);
            if (format == bmdFormat8BitYUV) {
                for (int i = 0; i < samples; ++i) row[i] = uint8_t(testSample(i, int(y), n) >> 2);
                continue;
            }
            for (int i = 0; i < samples; i += 3, row += 4) {
                uint32_t word = testSample(i, int(y), n);
                if (i + 1 < samples) word |= uint32_t(testSample(i + 1, int(y), n)) << 10;
                if (i + 2 < samples) word |= uint32_t(testSample(i + 2, int(y), n)) << 20;
                row[0] = uint8_t(word), row[1] = uint8_t(word >> 8), row[2] = uint8_t(word >> 16), row[3] = uint8_t(word >> 24);
            }
        }
    }

    IUnknown* owner_;
    std::mutex m_;
    std::condition_variable cv_;
    const ModeInfo* mode_ = nullptr;
    BMDPixelFormat format_ = bmdFormat10BitYUV;
    bool detect_ = false, told_ = false, running_ = false, quit_ = false;
    int channels_ = 0;
    IDeckLinkInputCallback* callback_ = nullptr;
    std::thread thread_;
};

class Attributes final : public IDeckLinkProfileAttributes {
public:
    explicit Attributes(IUnknown* owner) : owner_(owner) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override { return owner_->QueryInterface(iid, out); }
    ULONG STDMETHODCALLTYPE AddRef() override { return owner_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return owner_->Release(); }
    HRESULT STDMETHODCALLTYPE GetFlag(BMDDeckLinkAttributeID id, DlBool* v) override {
        if (id == BMDDeckLinkSupportsHDRMetadata || id == BMDDeckLinkSupportsInputFormatDetection) {
            *v = true;
            return S_OK;
        }
        *v = false;
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetInt(BMDDeckLinkAttributeID id, int64_t* v) override {
        if (id == BMDDeckLinkMaximumAudioChannels) *v = 16;
        else if (id == BMDDeckLinkVideoIOSupport) *v = bmdDeviceSupportsCapture | bmdDeviceSupportsPlayback;
        else return E_INVALIDARG;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFloat(BMDDeckLinkAttributeID, double*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetString(BMDDeckLinkAttributeID, DlString*) override { return E_INVALIDARG; }

private:
    IUnknown* owner_;
};

// The card: its output, input and attributes are parts of it, counted with it.
class Card final : public Unknown<IDeckLink> {
public:
    Card() : output_(this), input_(this), attributes_(this) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override {
        if (same(iid, IID_IDeckLink) || same(iid, kIidUnknown)) *out = static_cast<IDeckLink*>(this);
        else if (same(iid, IID_IDeckLinkOutput)) *out = static_cast<IDeckLinkOutput*>(&output_);
        else if (same(iid, IID_IDeckLinkInput)) *out = static_cast<IDeckLinkInput*>(&input_);
        else if (same(iid, IID_IDeckLinkProfileAttributes)) *out = static_cast<IDeckLinkProfileAttributes*>(&attributes_);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetModelName(DlString* name) override {
        *name = makeString("DeckLink Stand-in");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayName(DlString* name) override {
        *name = makeString("DeckLink Stand-in");
        return S_OK;
    }

private:
    Output output_;
    Input input_;
    Attributes attributes_;
};

class Iterator final : public Unknown<IDeckLinkIterator> {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* out) override {
        if (same(iid, IID_IDeckLinkIterator) || same(iid, kIidUnknown)) {
            AddRef();
            *out = static_cast<IDeckLinkIterator*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Next(IDeckLink** card) override {
        if (done_) {
            *card = nullptr;
            return S_FALSE;
        }
        done_ = true;
        *card = new Card;
        return S_OK;
    }

private:
    bool done_ = false;
};

}  // namespace

#ifdef _WIN32

namespace {

class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (same(iid, kIidClassFactory) || same(iid, kIidUnknown)) {
            *out = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** out) override {
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        Iterator* it = new Iterator;
        const HRESULT hr = it->QueryInterface(iid, out);
        it->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
} factory;

const wchar_t kClasses[] = L"Software\\Classes\\CLSID";
const wchar_t kKey[] = L"Software\\Classes\\CLSID\\{BA6C6F44-6DA5-4DCE-94AA-EE2D1372A676}";

}  // namespace

// (COM's two entry points, exported by fake_decklink.def as Windows declares them)
STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, LPVOID* out) {
    if (!same(clsid, CLSID_CDeckLinkIterator)) {
        *out = nullptr;
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    return factory.QueryInterface(iid, out);
}

STDAPI DllCanUnloadNow() { return S_FALSE; }

// Registers the stand-in's class for this user (on), or takes it away (off): 0 when done. Its key is volatile, never
// written to disk: a test that crashes before taking it away hides a real card's driver only until the user signs out.
FAKE_EXPORT int fake_decklink_register(int on) {
    if (!on) return RegDeleteTreeW(HKEY_CURRENT_USER, kKey) == ERROR_SUCCESS ? 0 : 1;
    HMODULE self = nullptr;
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&fake_decklink_register), &self) ||
        !GetModuleFileNameW(self, path, MAX_PATH))
        return 1;
    HKEY key = nullptr;
    // (the classes' own key kept as it is, or made to last: other programs' go in it)
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kClasses, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return 1;
    RegCloseKey(key);
    key = nullptr;
    RegDeleteTreeW(HKEY_CURRENT_USER, kKey);  // (one an earlier version left, which lasts)
    const std::wstring server = std::wstring(kKey) + L"\\InprocServer32";
    if (RegCreateKeyExW(HKEY_CURRENT_USER, server.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return 1;
    const wchar_t both[] = L"Both";
    const bool ok = RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(path), DWORD((wcslen(path) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS &&
                    RegSetValueExW(key, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(both), DWORD(sizeof both)) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok ? 0 : 1;
}

#else

FAKE_EXPORT IDeckLinkIterator* CreateDeckLinkIteratorInstance_0004() { return new Iterator; }

#endif

// The input's signal: a mode by its name here ("PAL"), at 10 bits or 8, or none (""). 0 when it is one of the card's.
FAKE_EXPORT int fake_decklink_signal(const char* mode, int tenBit) {
    const ModeInfo* m = modeNamed(mode);
    if (!m && *mode) return 1;
    std::lock_guard l(g.m);
    g.signal = m;
    g.signalTen = tenBit != 0;
    return 0;
}

// The signal lost for the next `frames` frames, then as it was.
FAKE_EXPORT void fake_decklink_lose(int frames) {
    std::lock_guard l(g.m);
    g.lose = frames;
}

// Forgets what was kept.
FAKE_EXPORT void fake_decklink_reset() {
    std::lock_guard l(g.m);
    const ModeInfo* signal = g.signal;
    const bool ten = g.signalTen;
    g.outMode.clear(), g.outFormat.clear(), g.tcFirst.clear(), g.tcLast.clear(), g.inMode.clear(), g.inFormat.clear();
    g.outEnables = g.shown = g.late = g.flushed = 0;
    g.rowBytes = 0;
    std::memset(g.first, 0, sizeof g.first);
    std::memset(g.middle, 0, sizeof g.middle);
    g.tcDrop = false;
    g.eotf = g.space = -1;
    g.maxLuminance = -1;
    g.shownAt.clear();
    g.audioChannels = 0, g.audioFrames = 0, g.a0 = g.a1 = 0;
    g.lose = 0, g.inDetect = false, g.formatChanges = g.delivered = g.noSignal = g.inChannels = g.modeLists = 0;
    g.signal = signal, g.signalTen = ten;
}

// What was kept, as "name=value" words (a frame's bytes as decimal numbers apart by commas; gaps, between frames shown,
// in milliseconds).
FAKE_EXPORT int fake_decklink_info(char* out, int size) {
    std::lock_guard l(g.m);
    auto bytes = [](const uint8_t* b) {
        std::string s;
        for (int i = 0; i < 8; ++i) s += (i ? "," : "") + std::to_string(b[i]);
        return s;
    };
    double gapMin = 0, gapMax = 0;
    for (size_t i = 1; i < g.shownAt.size(); ++i) {
        const double gap = (g.shownAt[i] - g.shownAt[i - 1]) * 1000;
        gapMin = i == 1 ? gap : std::min(gapMin, gap);
        gapMax = i == 1 ? gap : std::max(gapMax, gap);
    }
    char text[2048];
    std::snprintf(text, sizeof text,
                  "mode=%s enables=%d format=%s shown=%d late=%d flushed=%d rowbytes=%ld first=%s middle=%s tc=%s tclast=%s drop=%d "
                  "eotf=%lld space=%lld maxlum=%g ch=%d aframes=%lld a0=%g a1=%g span=%.3f gapmin=%.1f gapmax=%.1f "
                  "inmode=%s informat=%s detect=%d changes=%d delivered=%d nosignal=%d inch=%d modelists=%d",
                  g.outMode.c_str(), g.outEnables, g.outFormat.c_str(), g.shown, g.late, g.flushed, g.rowBytes, bytes(g.first).c_str(), bytes(g.middle).c_str(),
                  g.tcFirst.c_str(), g.tcLast.c_str(), g.tcDrop ? 1 : 0, (long long)g.eotf, (long long)g.space, g.maxLuminance, g.audioChannels,
                  (long long)g.audioFrames, g.a0, g.a1, g.shownAt.empty() ? 0.0 : g.shownAt.back(), gapMin, gapMax, g.inMode.c_str(), g.inFormat.c_str(),
                  g.inDetect ? 1 : 0, g.formatChanges, g.delivered, g.noSignal, g.inChannels, g.modeLists);
    const int n = int(std::strlen(text));
    if (out && size > 0) {
        std::strncpy(out, text, size_t(size - 1));
        out[size - 1] = 0;
    }
    return n;
}
