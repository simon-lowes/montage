// Montage — reference output through a Blackmagic DeckLink or UltraStudio (SDI and HDMI): scheduled playback paced by
// the card's clock, 10-bit v210 or 8-bit 4:2:2, RP 188 timecode, embedded 48 kHz audio, HDR10 / HLG metadata on HDMI
// and SDI where the card takes it; and capture from its inputs (render/DeckLinkInput.h). The Desktop Video driver's
// DeckLink API (SDK 12 interfaces, which later drivers still serve) is its library on Linux and macOS, loaded when it is
// installed, and its COM classes on Windows (third_party/decklink/win: the same interfaces with Windows' types, made
// by CoCreateInstance). MONTAGE_DECKLINK_LIBRARY names another library in the driver's place on Linux and macOS (the
// tests' stand-in card); on Windows the stand-in registers its COM class for the user instead.
#include "ReferenceOutput.h"
#include "DeckLinkInput.h"

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <numeric>
#include <utility>

#include "DeckLinkAPI.h"
#ifndef _WIN32
#include "audio/DynLib.h"
#endif

namespace montage::output {

namespace {

#if defined(_WIN32)
using DlString = BSTR;
using DlBool = BOOL;
std::string take(DlString s) {
    if (!s) return {};
    std::string out;
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
        out.resize(size_t(n));
        WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
        out.resize(size_t(n - 1));
    }
    SysFreeString(s);
    return out;
}
// (IUnknown's IID as a value, as the others have it: Windows' IID_IUnknown is in a library of its own)
const IID kIidUnknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
// COM on the calling thread for as long as it runs (the driver's objects take calls from any thread). A thread that
// already has COM in another apartment (the window's) keeps it.
void comHere() {
    thread_local struct Com {
        bool ok = false;
        Com() {
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ok = hr == S_OK || hr == S_FALSE;
        }
        ~Com() {
            if (ok) CoUninitialize();
        }
    } com;
    (void)com;
}
#elif defined(__APPLE__)
using DlString = CFStringRef;
using DlBool = bool;
std::string take(DlString s) {
    if (!s) return {};
    char buf[512] = {};
    CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8);
    CFRelease(s);
    return buf;
}
const char* const kLibrary = "/Library/Frameworks/DeckLinkAPI.framework/DeckLinkAPI";
// IUnknown's IID as bytes (macOS's IUnknownUUID is a CFUUIDRef, and it has no IID_IUnknown).
const REFIID kIidUnknown = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
void comHere() {}
#else
using DlString = const char*;
using DlBool = bool;
std::string take(DlString s) {
    if (!s) return {};
    std::string out = s;
    free(const_cast<char*>(s));
    return out;
}
const char* const kLibrary = "libDeckLinkAPI.so";
const REFIID kIidUnknown = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
void comHere() {}
#endif

// (an interface's id: Windows' REFIID is a reference to it, the others' the bytes themselves)
#ifdef _WIN32
using DlIid = IID;
#else
using DlIid = REFIID;
#endif
bool sameIid(const DlIid& a, const DlIid& b) { return std::memcmp(&a, &b, 16) == 0; }

// The driver's API: whether it is there (and why not), and its iterator of cards. A driver that is there stays loaded;
// one that is not is looked for again next time (installed since, or, in the tests, a stand-in named).
struct DlApi {
    bool ok = false;
    std::string error;
#ifndef _WIN32
    plugins::DynLib lib;
    IDeckLinkIterator* (*create)() = nullptr;
#endif
    IDeckLinkIterator* createIterator() const {
#ifdef _WIN32
        comHere();
        void* it = nullptr;
        if (CoCreateInstance(CLSID_CDeckLinkIterator, nullptr, CLSCTX_ALL, IID_IDeckLinkIterator, &it) != S_OK) return nullptr;
        return static_cast<IDeckLinkIterator*>(it);
#else
        return create ? create() : nullptr;
#endif
    }
};

std::shared_ptr<const DlApi> api() {
    static std::mutex m;
    std::lock_guard lock(m);
#ifdef _WIN32
    // (its class registered: Desktop Video's, or a stand-in's for this user; looked for each time, as it may come later)
    auto a = std::make_shared<DlApi>();
    if (IDeckLinkIterator* it = a->createIterator()) {
        it->Release();
        a->ok = true;
    } else {
        a->error = "Blackmagic Desktop Video is not installed (blackmagicdesign.com/support)";
    }
    return a;
#else
    static std::map<std::string, std::shared_ptr<DlApi>> loaded;
    const char* env = std::getenv("MONTAGE_DECKLINK_LIBRARY");
    const std::string path = env && *env ? env : kLibrary;
    if (auto it = loaded.find(path); it != loaded.end()) return it->second;
    auto a = std::make_shared<DlApi>();
    std::string why;
    if (!a->lib.open(path, &why)) {
        a->error = "Blackmagic Desktop Video is not installed (blackmagicdesign.com/support)";
        return a;
    }
    a->create = reinterpret_cast<IDeckLinkIterator* (*)()>(a->lib.symbol("CreateDeckLinkIteratorInstance_0004"));
    a->ok = a->create != nullptr;
    if (!a->ok) {
        a->error = "The Desktop Video installed is too old (version 12 or later needed)";
        return a;
    }
    loaded[path] = a;
    return a;
#endif
}

template <typename T>
struct Ref {
    T* p = nullptr;
    Ref() = default;
    explicit Ref(T* x) : p(x) {}
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    Ref(Ref&& o) noexcept : p(o.p) { o.p = nullptr; }
    Ref& operator=(Ref&& o) noexcept {
        reset();
        p = o.p;
        o.p = nullptr;
        return *this;
    }
    ~Ref() { reset(); }
    void reset() {
        if (p) p->Release();
        p = nullptr;
    }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

template <typename T>
Ref<T> query(IUnknown* from, REFIID iid) {
    void* out = nullptr;
    if (!from || from->QueryInterface(iid, &out) != S_OK) return {};
    return Ref<T>(static_cast<T*>(out));
}

// The cards with outputs, in the order the driver lists them; `id` "<n>:<name>".
struct Card {
    std::string id, name;
    Ref<IDeckLink> deckLink;
};
// (`input`: the cards with inputs, else those with outputs)
std::vector<Card> cards(bool input = false) {
    std::vector<Card> out;
    const auto a = api();
    if (!a->ok) return out;
    Ref<IDeckLinkIterator> it(a->createIterator());
    if (!it) return out;
    IDeckLink* d = nullptr;
    for (int n = 0; it->Next(&d) == S_OK; ++n) {
        Ref<IDeckLink> dl(d);
        if (input ? !query<IDeckLinkInput>(dl.p, IID_IDeckLinkInput) : !query<IDeckLinkOutput>(dl.p, IID_IDeckLinkOutput)) continue;
        DlString name = nullptr;
        dl->GetDisplayName(&name);
        Card c;
        c.name = take(name);
        c.id = std::to_string(n) + ":" + c.name;
        c.deckLink = std::move(dl);
        out.push_back(std::move(c));
    }
    return out;
}

// A frame the card made, with HDR metadata the card reads from it (SDK 12 has no mutable metadata on its own frames).
class HdrFrame : public IDeckLinkVideoFrame, public IDeckLinkVideoFrameMetadataExtensions {
public:
    IDeckLinkMutableVideoFrame* inner = nullptr;
    Signal signal;
    // IUnknown (owned by the backend: its count is not what frees it)
    HRESULT QueryInterface(REFIID iid, LPVOID* out) override {
        if (sameIid(iid, IID_IDeckLinkVideoFrameMetadataExtensions)) {
            *out = static_cast<IDeckLinkVideoFrameMetadataExtensions*>(this);
        } else if (sameIid(iid, IID_IDeckLinkVideoFrame) || sameIid(iid, kIidUnknown)) {
            *out = static_cast<IDeckLinkVideoFrame*>(this);
        } else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG AddRef() override { return ++refs_; }
    ULONG Release() override { return --refs_; }
    // IDeckLinkVideoFrame
    long GetWidth() override { return inner->GetWidth(); }
    long GetHeight() override { return inner->GetHeight(); }
    long GetRowBytes() override { return inner->GetRowBytes(); }
    BMDPixelFormat GetPixelFormat() override { return inner->GetPixelFormat(); }
    BMDFrameFlags GetFlags() override { return inner->GetFlags() | bmdFrameContainsHDRMetadata; }
    HRESULT GetBytes(void** buffer) override { return inner->GetBytes(buffer); }
    HRESULT GetTimecode(BMDTimecodeFormat format, IDeckLinkTimecode** tc) override { return inner->GetTimecode(format, tc); }
    HRESULT GetAncillaryData(IDeckLinkVideoFrameAncillary** anc) override { return inner->GetAncillaryData(anc); }
    // IDeckLinkVideoFrameMetadataExtensions: CEA-861.3's EOTF (0 SDR, 2 PQ, 3 HLG), BT.2020, the mastering display
    // and light levels.
    HRESULT GetInt(BMDDeckLinkFrameMetadataID id, int64_t* v) override {
        if (id == bmdDeckLinkFrameMetadataHDRElectroOpticalTransferFunc) *v = signal.eotf == Eotf::Pq ? 2 : signal.eotf == Eotf::Hlg ? 3 : 0;
        else if (id == bmdDeckLinkFrameMetadataColorspace) *v = signal.bt2020 ? bmdColorspaceRec2020 : bmdColorspaceRec709;
        else return E_INVALIDARG;
        return S_OK;
    }
    HRESULT GetFloat(BMDDeckLinkFrameMetadataID id, double* v) override {
        // P3-D65 or BT.2020 primaries, D65 white.
        const double p3[6] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060}, bt2020[6] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046};
        const double* pr = signal.masteringP3 ? p3 : bt2020;
        if (!signal.hdrMetadata) return E_INVALIDARG;  // (HDR10's static metadata turned off, or HLG: the EOTF alone)
        switch (id) {
            case bmdDeckLinkFrameMetadataHDRDisplayPrimariesRedX: *v = pr[0]; break;
            case bmdDeckLinkFrameMetadataHDRDisplayPrimariesRedY: *v = pr[1]; break;
            case bmdDeckLinkFrameMetadataHDRDisplayPrimariesGreenX: *v = pr[2]; break;
            case bmdDeckLinkFrameMetadataHDRDisplayPrimariesGreenY: *v = pr[3]; break;
            case bmdDeckLinkFrameMetadataHDRDisplayPrimariesBlueX: *v = pr[4]; break;
            case bmdDeckLinkFrameMetadataHDRDisplayPrimariesBlueY: *v = pr[5]; break;
            case bmdDeckLinkFrameMetadataHDRWhitePointX: *v = 0.3127; break;
            case bmdDeckLinkFrameMetadataHDRWhitePointY: *v = 0.3290; break;
            case bmdDeckLinkFrameMetadataHDRMaxDisplayMasteringLuminance: *v = signal.masteringPeak; break;
            case bmdDeckLinkFrameMetadataHDRMinDisplayMasteringLuminance: *v = signal.masteringMin; break;
            case bmdDeckLinkFrameMetadataHDRMaximumContentLightLevel: *v = signal.maxCll; break;
            case bmdDeckLinkFrameMetadataHDRMaximumFrameAverageLightLevel: *v = signal.maxFall; break;
            default: return E_INVALIDARG;
        }
        return S_OK;
    }
    HRESULT GetFlag(BMDDeckLinkFrameMetadataID, DlBool*) override { return E_INVALIDARG; }
    HRESULT GetString(BMDDeckLinkFrameMetadataID, DlString*) override { return E_INVALIDARG; }
    HRESULT GetBytes(BMDDeckLinkFrameMetadataID, void*, uint32_t*) override { return E_INVALIDARG; }

private:
    std::atomic<ULONG> refs_{1};
};

class DeckLinkBackend : public Backend, public IDeckLinkVideoOutputCallback {
public:
    ~DeckLinkBackend() override { close(); }
    std::string name() const override { return "DeckLink"; }
    bool available(std::string* why) override {
        const auto a = api();
        if (!a->ok && why) *why = a->error;
        return a->ok;
    }
    std::vector<Device> devices() override {
        comHere();
        std::vector<Device> out;
        for (Card& c : cards()) {
            Device d;
            d.id = c.id;
            d.name = c.name;
            auto o = query<IDeckLinkOutput>(c.deckLink.p, IID_IDeckLinkOutput);
            IDeckLinkDisplayModeIterator* modes = nullptr;
            bool tenBit = false;
            if (o && o->GetDisplayModeIterator(&modes) == S_OK) {
                Ref<IDeckLinkDisplayModeIterator> mit(modes);
                IDeckLinkDisplayMode* m = nullptr;
                while (mit->Next(&m) == S_OK) {
                    Ref<IDeckLinkDisplayMode> mode(m);
                    DlBool ok8 = false, ok10 = false;
                    o->DoesSupportVideoMode(bmdVideoConnectionUnspecified, mode->GetDisplayMode(), bmdFormat8BitYUV, bmdNoVideoOutputConversion,
                                            bmdSupportedVideoModeDefault, nullptr, &ok8);
                    o->DoesSupportVideoMode(bmdVideoConnectionUnspecified, mode->GetDisplayMode(), bmdFormat10BitYUV, bmdNoVideoOutputConversion,
                                            bmdSupportedVideoModeDefault, nullptr, &ok10);
                    if (!ok8 && !ok10) continue;
                    tenBit |= ok10;
                    BMDTimeValue duration = 0;
                    BMDTimeScale scale = 0;
                    mode->GetFrameRate(&duration, &scale);
                    if (duration <= 0 || scale <= 0) continue;
                    Mode x;
                    x.width = int(mode->GetWidth());
                    x.height = int(mode->GetHeight());
                    x.fps = {int(scale), int(duration)};
                    const BMDFieldDominance f = mode->GetFieldDominance();
                    x.interlaced = f == bmdLowerFieldFirst || f == bmdUpperFieldFirst;
                    x.lowerFirst = f == bmdLowerFieldFirst;
                    x.name = modeName(x.width, x.height, x.fps, x.interlaced);
                    x.id = int64_t(mode->GetDisplayMode());
                    // SD: its 4:3 pixels, and the same signal again as 16:9 (anamorphic).
                    const bool sd = x.width == 720 && x.height <= 576;
                    if (sd) x.pixelAspect = sdPixelAspect(x.height, false);
                    if (!findMode(d.modes, x.name)) d.modes.push_back(x);
                    if (sd && !findMode(d.modes, x.name + " 16:9")) {
                        Mode wide = x;
                        wide.name += " 16:9";
                        wide.pixelAspect = sdPixelAspect(x.height, true);
                        d.modes.push_back(wide);
                    }
                }
            }
            d.formats = tenBit ? std::vector<PixelFormat>{PixelFormat::V210, PixelFormat::Uyvy8} : std::vector<PixelFormat>{PixelFormat::Uyvy8};
            auto attrs = query<IDeckLinkProfileAttributes>(c.deckLink.p, IID_IDeckLinkProfileAttributes);
            DlBool hdr = false;
            int64_t channels = 2;
            if (attrs) {
                attrs->GetFlag(BMDDeckLinkSupportsHDRMetadata, &hdr);
                attrs->GetInt(BMDDeckLinkMaximumAudioChannels, &channels);
            }
            d.hdr = hdr != 0;
            d.audioChannels.clear();
            for (int n : {2, 8, 16})
                if (n <= channels) d.audioChannels.push_back(n);
            d.audioRates = {48000};
            out.push_back(std::move(d));
        }
        return out;
    }

    bool open(const Device& device, const Mode& mode, const Signal& signal, int audioChannels, int, std::string* error) override {
        comHere();
        close();
        auto fail = [&](const std::string& why) {
            if (error) *error = why;
            close();
            return false;
        };
        if (const auto a = api(); !a->ok) return fail(a->error);
        for (Card& c : cards())
            if (c.id == device.id) deckLink_ = std::move(c.deckLink);
        if (!deckLink_) return fail("The DeckLink device is not there any more");
        hdrCard_ = device.hdr;
        output_ = query<IDeckLinkOutput>(deckLink_.p, IID_IDeckLinkOutput);
        if (!output_) return fail("The DeckLink device has no output");
        // Its frame duration in the card's time scale.
        IDeckLinkDisplayModeIterator* modes = nullptr;
        duration_ = 0;
        if (output_->GetDisplayModeIterator(&modes) == S_OK) {
            Ref<IDeckLinkDisplayModeIterator> mit(modes);
            IDeckLinkDisplayMode* m = nullptr;
            while (mit->Next(&m) == S_OK) {
                Ref<IDeckLinkDisplayMode> dm(m);
                if (int64_t(dm->GetDisplayMode()) == mode.id) dm->GetFrameRate(&duration_, &scale_);
            }
        }
        if (duration_ <= 0) return fail("The DeckLink device has no " + mode.name + " mode");
        signal_ = signal;
        format_ = signal.format == PixelFormat::V210 ? bmdFormat10BitYUV : bmdFormat8BitYUV;
        if (output_->EnableVideoOutput(BMDDisplayMode(mode.id), bmdVideoOutputRP188) != S_OK &&
            output_->EnableVideoOutput(BMDDisplayMode(mode.id), bmdVideoOutputFlagDefault) != S_OK)
            return fail("The DeckLink device would not start " + mode.name + " (is it in use?)");
        videoOn_ = true;
        channels_ = audioChannels;
        if (channels_ > 0 && output_->EnableAudioOutput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, uint32_t(channels_),
                                                        bmdAudioOutputStreamTimestamped) != S_OK)
            channels_ = 0;
        audioOn_ = channels_ > 0;
        // A few frames of its own in turn, each back when the card has shown it.
        width_ = mode.width;
        height_ = mode.height;
        const long rowBytes = long(rowBytes_ = output::rowBytes(signal.format, mode.width));
        for (int i = 0; i < kFrames; ++i) {
            IDeckLinkMutableVideoFrame* f = nullptr;
            if (output_->CreateVideoFrame(width_, height_, int32_t(rowBytes), format_, bmdFrameFlagDefault, &f) != S_OK || !f)
                return fail("The DeckLink device could not make frames");
            slots_[i].frame = f;
            slots_[i].hdr.inner = f;
            slots_[i].hdr.signal = signal;
            slots_[i].busy = false;
        }
        output_->SetScheduledFrameCompletionCallback(this);
        if (audioOn_) output_->BeginAudioPreroll();
        scheduled_ = 0;
        audioTime_ = 0;
        started_ = false;
        stopped_ = false;
        return true;
    }

    bool send(const VideoFrame& vf, const Audio& a) override {
        comHere();
        if (!output_) return false;
        // A frame the card is done with (it paces the output: kFrames - 1 wait to be shown).
        int slot = -1;
        {
            std::unique_lock lock(m_);
            const bool got = cv_.wait_for(lock, std::chrono::seconds(2), [&] {
                if (stopped_) return true;
                for (int i = 0; i < kFrames; ++i)
                    if (!slots_[i].busy) return true;
                return false;
            });
            if (!got || stopped_) return false;
            for (int i = 0; i < kFrames && slot < 0; ++i)
                if (!slots_[i].busy) slot = i;
            slots_[slot].busy = true;
        }
        Slot& s = slots_[slot];
        void* bytes = nullptr;
        if (s.frame->GetBytes(&bytes) != S_OK || !bytes) return false;
        const size_t dst = size_t(s.frame->GetRowBytes()), src = vf.stride, n = std::min(dst, src);
        for (int y = 0; y < height_; ++y) std::memcpy(static_cast<uint8_t*>(bytes) + size_t(y) * dst, vf.data + size_t(y) * src, n);
        const Timecode& tc = vf.timecode;
        s.frame->SetTimecodeFromComponents(bmdTimecodeRP188Any, uint8_t(tc.hours), uint8_t(tc.minutes), uint8_t(tc.seconds), uint8_t(tc.frames),
                                           tc.dropFrame ? bmdTimecodeIsDropFrame : bmdTimecodeFlagDefault);
        // (a card that takes no HDR metadata gets the frame as it is)
        IDeckLinkVideoFrame* shown = hdrCard_ && (signal_.eotf != Eotf::Sdr || signal_.bt2020) ? static_cast<IDeckLinkVideoFrame*>(&s.hdr)
                                                                                    : static_cast<IDeckLinkVideoFrame*>(s.frame);
        if (output_->ScheduleVideoFrame(shown, scheduled_ * duration_, duration_, scale_) != S_OK) {
            std::lock_guard lock(m_);
            s.busy = false;
        }
        // Its sound, as 32-bit integers on the 48 kHz time line.
        if (audioOn_ && a.frames > 0) {
            pcm_.resize(size_t(a.frames) * size_t(channels_));
            for (size_t i = 0; i < pcm_.size(); ++i) {
                const double v = a.samples && a.channels == channels_ ? std::clamp(double(a.samples[i]), -1.0, 1.0) : 0.0;
                pcm_[i] = int32_t(std::lround(v * 2147483647.0));
            }
            uint32_t written = 0;
            output_->ScheduleAudioSamples(pcm_.data(), uint32_t(a.frames), audioTime_, 48000, &written);
            audioTime_ += a.frames;
        }
        ++scheduled_;
        if (!started_ && scheduled_ >= kPreroll) {
            if (audioOn_) output_->EndAudioPreroll();
            started_ = output_->StartScheduledPlayback(0, scale_, 1.0) == S_OK;
            if (!started_) return false;
        }
        return true;
    }

    void close() override {
        comHere();
        if (output_) {
            if (started_) output_->StopScheduledPlayback(0, nullptr, 0);
            output_->SetScheduledFrameCompletionCallback(nullptr);
            if (audioOn_) output_->DisableAudioOutput();
            if (videoOn_) output_->DisableVideoOutput();
        }
        for (Slot& s : slots_) {
            if (s.frame) s.frame->Release();
            s.frame = nullptr;
            s.hdr.inner = nullptr;
            s.busy = false;
        }
        output_.reset();
        deckLink_.reset();
        started_ = videoOn_ = audioOn_ = false;
    }
    void wake() override {
        std::lock_guard lock(m_);
        stopped_ = true;
        cv_.notify_all();
    }

    // IDeckLinkVideoOutputCallback
    HRESULT ScheduledFrameCompleted(IDeckLinkVideoFrame* done, BMDOutputFrameCompletionResult) override {
        std::lock_guard lock(m_);
        for (Slot& s : slots_)
            if (done == s.frame || done == static_cast<IDeckLinkVideoFrame*>(&s.hdr)) s.busy = false;
        cv_.notify_all();
        return S_OK;
    }
    HRESULT ScheduledPlaybackHasStopped() override { return S_OK; }
    HRESULT QueryInterface(REFIID iid, LPVOID* out) override {
        if (sameIid(iid, IID_IDeckLinkVideoOutputCallback) || sameIid(iid, kIidUnknown)) {
            *out = static_cast<IDeckLinkVideoOutputCallback*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    // (Owned by Montage, not by its count.)
    ULONG AddRef() override { return 1; }
    ULONG Release() override { return 1; }

private:
    static constexpr int kFrames = 5, kPreroll = 3;
    struct Slot {
        IDeckLinkMutableVideoFrame* frame = nullptr;
        HdrFrame hdr;
        bool busy = false;
    };
    Ref<IDeckLink> deckLink_;
    Ref<IDeckLinkOutput> output_;
    Signal signal_;
    BMDPixelFormat format_ = bmdFormat10BitYUV;
    BMDTimeValue duration_ = 0;
    BMDTimeScale scale_ = 0;
    int width_ = 0, height_ = 0, channels_ = 0;
    size_t rowBytes_ = 0;
    bool videoOn_ = false, audioOn_ = false, started_ = false, hdrCard_ = false;
    int64_t scheduled_ = 0, audioTime_ = 0;
    Slot slots_[kFrames];
    std::vector<int32_t> pcm_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stopped_ = false;
};

// ---- Capture.

// A display mode as Montage names it.
Mode modeOf(IDeckLinkDisplayMode* mode) {
    Mode x;
    BMDTimeValue duration = 0;
    BMDTimeScale scale = 0;
    mode->GetFrameRate(&duration, &scale);
    x.width = int(mode->GetWidth());
    x.height = int(mode->GetHeight());
    // (in its lowest terms: a card gives 50000/1000 for 50 frames a second)
    const int64_t num = std::max<int64_t>(scale, 1), den = std::max<int64_t>(duration, 1), g = std::gcd(num, den);
    x.fps = {int(num / g), int(den / g)};
    const BMDFieldDominance f = mode->GetFieldDominance();
    x.interlaced = f == bmdLowerFieldFirst || f == bmdUpperFieldFirst;
    x.lowerFirst = f == bmdLowerFieldFirst;
    x.name = modeName(x.width, x.height, x.fps, x.interlaced);
    x.id = int64_t(mode->GetDisplayMode());
    if (x.width == 720 && x.height <= 576) x.pixelAspect = sdPixelAspect(x.height, false);
    return x;
}

// The modes a card's input takes (at 8 or 10 bits), and whether any at 10.
std::vector<Mode> inputModes(IDeckLinkInput* in, bool* tenBit) {
    std::vector<Mode> out;
    IDeckLinkDisplayModeIterator* it = nullptr;
    if (!in || in->GetDisplayModeIterator(&it) != S_OK || !it) return out;
    Ref<IDeckLinkDisplayModeIterator> modes(it);
    IDeckLinkDisplayMode* m = nullptr;
    while (modes->Next(&m) == S_OK) {
        Ref<IDeckLinkDisplayMode> mode(m);
        DlBool ok8 = false, ok10 = false;
        in->DoesSupportVideoMode(bmdVideoConnectionUnspecified, mode->GetDisplayMode(), bmdFormat8BitYUV, bmdNoVideoInputConversion,
                                 bmdSupportedVideoModeDefault, nullptr, &ok8);
        in->DoesSupportVideoMode(bmdVideoConnectionUnspecified, mode->GetDisplayMode(), bmdFormat10BitYUV, bmdNoVideoInputConversion,
                                 bmdSupportedVideoModeDefault, nullptr, &ok10);
        if (!ok8 && !ok10) continue;
        BMDTimeValue duration = 0;
        BMDTimeScale scale = 0;
        mode->GetFrameRate(&duration, &scale);
        if (duration <= 0 || scale <= 0) continue;
        if (tenBit && ok10) *tenBit = true;
        Mode x = modeOf(mode.p);
        if (!findMode(out, x.name)) out.push_back(x);
    }
    return out;
}

// v210 rows (six pixels in four 32-bit words, Cb Y Cr Y ... in order) and UYVY rows (Cb Y Cr Y bytes) as a raster's
// 4:2:2 samples, which come in the same order.
void unpackV210(const uint8_t* src, size_t stride, st2110::Raster& r) {
    const int n = r.rowSamples();
    for (int y = 0; y < r.height; ++y) {
        const uint8_t* p = src + size_t(y) * stride;
        uint16_t* d = r.row(y);
        for (int i = 0; i < n; i += 3, p += 4) {
            const uint32_t w = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
            d[i] = uint16_t(w & 0x3FF);
            if (i + 1 < n) d[i + 1] = uint16_t(w >> 10 & 0x3FF);
            if (i + 2 < n) d[i + 2] = uint16_t(w >> 20 & 0x3FF);
        }
    }
}
void unpackUyvy(const uint8_t* src, size_t stride, st2110::Raster& r) {
    const int n = r.rowSamples();
    for (int y = 0; y < r.height; ++y) {
        const uint8_t* p = src + size_t(y) * stride;
        uint16_t* d = r.row(y);
        for (int i = 0; i < n; ++i) d[i] = p[i];
    }
}

// A card's input, as received ST 2110 frames: its pictures unpacked, its sound as floats, its RP 188 time code. The
// driver calls in on a thread of its own; a few pictures wait for the reader, the oldest let go (and counted) when it
// falls behind, its sound kept. Where the card finds the signal's format, a change of it starts the input again in the new mode (and
// the depth the signal has, when 10-bit was asked for).
class DeckLinkSource : public st2110::Input::FrameSource, public IDeckLinkInputCallback {
public:
    ~DeckLinkSource() override { stop(); }

    bool start(Ref<IDeckLink> deckLink, const DeckLinkInputOptions& o, std::string* error) {
        auto fail = [&](const std::string& why) {
            if (error) *error = why;
            stop();
            return false;
        };
        deckLink_ = std::move(deckLink);
        input_ = query<IDeckLinkInput>(deckLink_.p, IID_IDeckLinkInput);
        if (!input_) return fail("The DeckLink device has no input");
        queue_ = std::max(1, o.queue);
        bool detects = false;
        int64_t most = 2;
        if (auto attrs = query<IDeckLinkProfileAttributes>(deckLink_.p, IID_IDeckLinkProfileAttributes)) {
            DlBool d = false;
            if (attrs->GetFlag(BMDDeckLinkSupportsInputFormatDetection, &d) == S_OK) detects = d != 0;
            attrs->GetInt(BMDDeckLinkMaximumAudioChannels, &most);
        }
        bool tenBit = false;
        const std::vector<Mode> modes = inputModes(input_.p, &tenBit);
        if (modes.empty()) return fail("The DeckLink device takes in no video mode");
        const bool automatic = o.mode.empty() || o.mode == "auto";
        const Mode* mode = automatic ? &modes.front() : findMode(modes, o.mode);
        if (!mode) {
            std::string names;
            for (const Mode& m : modes) names += (names.empty() ? "" : ", ") + m.name;
            return fail("The DeckLink input has no mode " + o.mode + " (it has " + names + ")");
        }
        wantTen_ = o.tenBit && tenBit;
        DlBool ten = false;
        input_->DoesSupportVideoMode(bmdVideoConnectionUnspecified, BMDDisplayMode(mode->id), bmdFormat10BitYUV, bmdNoVideoInputConversion,
                                     bmdSupportedVideoModeDefault, nullptr, &ten);
        format_ = wantTen_ && ten ? bmdFormat10BitYUV : bmdFormat8BitYUV;
        detect_ = automatic && detects;
        setMode(*mode, format_);
        if (input_->EnableVideoInput(BMDDisplayMode(mode->id), format_, detect_ ? bmdVideoInputEnableFormatDetection : bmdVideoInputFlagDefault) != S_OK)
            return fail("The DeckLink input would not take " + mode->name + " (is another program using it?)");
        videoOn_ = true;
        if (o.audioChannels > 0) {
            // (the fewest of 2, 8 and 16 that hold those asked for, as the card has them)
            int n = 2;
            for (int c : {2, 8, 16})
                if (c <= most) {
                    n = c;
                    if (c >= o.audioChannels) break;
                }
            if (input_->EnableAudioInput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, uint32_t(n)) != S_OK)
                return fail("The DeckLink input would not take its sound");
            audioOn_ = true;
            std::lock_guard lock(m_);
            channels_ = n;
        }
        if (input_->SetCallback(this) != S_OK || input_->StartStreams() != S_OK) return fail("The DeckLink input would not start");
        started_ = true;
        return true;
    }

    void stop() {
        comHere();
        if (input_) {
            if (started_) input_->StopStreams();
            input_->SetCallback(nullptr);
            if (audioOn_) input_->DisableAudioInput();
            if (videoOn_) input_->DisableVideoInput();
        }
        input_.reset();
        deckLink_.reset();
        started_ = videoOn_ = audioOn_ = false;
        std::lock_guard lock(m_);
        stopped_ = true;
        cv_.notify_all();
    }

    // st2110::Input::FrameSource
    bool next(st2110::InputFrame& out, int ms) override {
        std::unique_lock lock(m_);
        cv_.wait_for(lock, std::chrono::milliseconds(std::max(0, ms)), [&] { return stopped_ || !held_.empty(); });
        if (held_.empty()) return false;
        out = std::move(held_.front());
        held_.pop_front();
        return true;
    }
    st2110::VideoFormat video() const override {
        std::lock_guard lock(m_);
        return video_;
    }
    st2110::AudioFormat audio() const override {
        std::lock_guard lock(m_);
        st2110::AudioFormat a;
        a.channels = channels_;
        a.rate = 48000;
        a.bits = 24;
        return a;
    }
    st2110::InputStats stats() const override {
        std::lock_guard lock(m_);
        return stats_;
    }

    // IDeckLinkInputCallback
    HRESULT VideoInputFormatChanged(BMDVideoInputFormatChangedEvents events, IDeckLinkDisplayMode* mode, BMDDetectedVideoInputFormatFlags flags) override {
        if (!mode || !input_ || !detect_) return S_OK;
        const BMDPixelFormat format =
            wantTen_ && (flags & (bmdDetectedVideoInput10BitDepth | bmdDetectedVideoInput12BitDepth)) ? bmdFormat10BitYUV : bmdFormat8BitYUV;
        const bool changed = events & (bmdVideoInputDisplayModeChanged | bmdVideoInputFieldDominanceChanged);
        if (!changed && format == format_) return S_OK;
        input_->PauseStreams();
        {
            std::lock_guard lock(m_);
            carried_.clear(), lost_ = false;  // (of the signal before)
        }
        if (input_->EnableVideoInput(mode->GetDisplayMode(), format, bmdVideoInputEnableFormatDetection) == S_OK) {
            format_ = format;
            setMode(modeOf(mode), format);
            // (the colour the mode says it has)
            std::lock_guard lock(m_);
            if (mode->GetFlags() & bmdDisplayModeColorspaceRec2020) video_.colorimetry = "BT2020";
        }
        input_->FlushStreams();
        input_->StartStreams();
        return S_OK;
    }

    HRESULT VideoInputFrameArrived(IDeckLinkVideoInputFrame* frame, IDeckLinkAudioInputPacket* packet) override {
        // Its sound, as floats.
        std::vector<float> sound;
        int channels = 0;
        {
            std::lock_guard lock(m_);
            channels = channels_;
        }
        void* bytes = nullptr;
        if (packet && channels > 0 && packet->GetBytes(&bytes) == S_OK && bytes) {
            const long n = std::max(0L, packet->GetSampleFrameCount());
            const auto* p = static_cast<const int32_t*>(bytes);
            sound.resize(size_t(n) * size_t(channels));
            for (size_t i = 0; i < sound.size(); ++i) sound[i] = float(double(p[i]) / 2147483648.0);
        }
        if (!frame || (frame->GetFlags() & bmdFrameHasNoInputSource)) {
            // (no picture come: its sound goes with the next frame that has one. No signal: what the card gives as sound
            // then is let go, or it would go in at the time of the picture after, and push that one's own sound out; the
            // next frame says there was a loss, for the gap to be filled)
            std::lock_guard lock(m_);
            if (frame) ++stats_.incomplete, carried_.clear(), lost_ = true;
            else if (!lost_ && carried_.size() < size_t(48000) * size_t(std::max(channels, 1))) carried_.insert(carried_.end(), sound.begin(), sound.end());
            return S_OK;
        }
        st2110::VideoFormat v;
        {
            std::lock_guard lock(m_);
            v = video_;
        }
        auto f = std::make_unique<st2110::InputFrame>();
        const bool ten = frame->GetPixelFormat() == bmdFormat10BitYUV;
        f->picture = st2110::Raster(int(frame->GetWidth()), int(frame->GetHeight()), st2110::Sampling::Ycc422, ten ? 10 : 8);
        bytes = nullptr;
        if (frame->GetBytes(&bytes) == S_OK && bytes) {
            const size_t stride = size_t(std::max(0L, frame->GetRowBytes()));
            if (ten) unpackV210(static_cast<const uint8_t*>(bytes), stride, f->picture);
            else unpackUyvy(static_cast<const uint8_t*>(bytes), stride, f->picture);
        }
        // Its RP 188 time code (above 30 frames a second, the frame pair's count and its field mark, as frames).
        IDeckLinkTimecode* tc = nullptr;
        if (frame->GetTimecode(bmdTimecodeRP188Any, &tc) == S_OK && tc) {
            Ref<IDeckLinkTimecode> t(tc);
            uint8_t h = 0, m = 0, s = 0, fr = 0;
            if (t->GetComponents(&h, &m, &s, &fr) == S_OK) {
                const BMDTimecodeFlags flags = t->GetFlags();
                const bool pairs = v.fps.den > 0 && double(v.fps.num) / v.fps.den > 30.5;
                f->hasTimecode = true;
                f->timecode.hours = h;
                f->timecode.minutes = m;
                f->timecode.seconds = s;
                f->timecode.frames = pairs ? fr * 2 + ((flags & bmdTimecodeFieldMark) ? 1 : 0) : fr;
                f->timecode.dropFrame = (flags & bmdTimecodeIsDropFrame) != 0;
            }
        }
        // (HDR: the EOTF and colour its metadata gives, as the feed's)
        if (frame->GetFlags() & bmdFrameContainsHDRMetadata)
            if (auto meta = query<IDeckLinkVideoFrameMetadataExtensions>(frame, IID_IDeckLinkVideoFrameMetadataExtensions)) {
                int64_t eotf = 0, space = 0;
                std::lock_guard lock(m_);
                if (meta->GetInt(bmdDeckLinkFrameMetadataHDRElectroOpticalTransferFunc, &eotf) == S_OK)
                    video_.tcs = eotf == 2 ? "PQ" : eotf == 3 ? "HLG" : "SDR";
                if (meta->GetInt(bmdDeckLinkFrameMetadataColorspace, &space) == S_OK && space == bmdColorspaceRec2020)
                    video_.colorimetry = video_.tcs == "SDR" ? "BT2020" : "BT2100";
            }
        BMDTimeValue at = 0, duration = 0;
        frame->GetStreamTime(&at, &duration, 1000000000);
        f->ptpNs = int64_t(at);
        f->rtpTimestamp = uint32_t(int64_t(at) / 1000 * 9 / 100);
        std::lock_guard lock(m_);
        f->video = video_;
        f->video->width = f->picture.width, f->video->height = f->picture.height;
        f->number = number_++;
        f->audio = std::move(carried_);
        carried_.clear();
        f->audio.insert(f->audio.end(), sound.begin(), sound.end());
        f->channels = channels_;
        ++stats_.frames;
        // (the reader behind: the oldest picture let go, its sound still handed over at its time, as other feeds' is; ten
        // seconds or so of that at most, for a reader that has stopped)
        if (std::count_if(held_.begin(), held_.end(), [](const st2110::InputFrame& h) { return h.picture.width > 0; }) >= queue_) {
            const auto oldest = std::find_if(held_.begin(), held_.end(), [](const st2110::InputFrame& h) { return h.picture.width > 0; });
            oldest->picture = {};
            ++stats_.dropped;
        }
        f->afterLoss = std::exchange(lost_, false);
        if (held_.size() >= 512) {
            held_.pop_front();
            held_.front().afterLoss = true;
        }
        held_.push_back(std::move(*f));
        cv_.notify_all();
        return S_OK;
    }

    HRESULT QueryInterface(REFIID iid, LPVOID* out) override {
        if (sameIid(iid, IID_IDeckLinkInputCallback) || sameIid(iid, kIidUnknown)) {
            *out = static_cast<IDeckLinkInputCallback*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    // (Owned by Montage, not by its count.)
    ULONG AddRef() override { return 1; }
    ULONG Release() override { return 1; }

private:
    void setMode(const Mode& m, BMDPixelFormat format) {
        std::lock_guard lock(m_);
        video_.width = m.width;
        video_.height = m.height;
        video_.fps = {m.fps.num, m.fps.den};
        video_.interlaced = m.interlaced;
        video_.sampling = st2110::Sampling::Ycc422;
        video_.depth = format == bmdFormat10BitYUV ? 10 : 8;
        video_.colorimetry = "BT709";
        video_.tcs = "SDR";
    }

    Ref<IDeckLink> deckLink_;
    Ref<IDeckLinkInput> input_;
    std::atomic<BMDPixelFormat> format_{bmdFormat10BitYUV};
    bool wantTen_ = false, detect_ = false, videoOn_ = false, audioOn_ = false, started_ = false;
    int queue_ = 8;
    mutable std::mutex m_;
    std::condition_variable cv_;
    bool stopped_ = false;
    st2110::VideoFormat video_;
    int channels_ = 0;
    int64_t number_ = 0;
    std::vector<float> carried_;
    bool lost_ = false;  // (no signal since the last frame)
    std::deque<st2110::InputFrame> held_;
    st2110::InputStats stats_;
};

}  // namespace

std::shared_ptr<Backend> makeDeckLinkBackend() { return std::make_shared<DeckLinkBackend>(); }

bool anyDeckLinkInput() {
    comHere();
    return !cards(true).empty();
}

std::vector<DeckLinkInputDevice> deckLinkInputs(std::string* why) {
    comHere();
    std::vector<DeckLinkInputDevice> out;
    const auto a = api();
    if (!a->ok) {
        if (why) *why = a->error;
        return out;
    }
    for (Card& c : cards(true)) {
        DeckLinkInputDevice d;
        d.id = c.id;
        d.name = c.name;
        auto in = query<IDeckLinkInput>(c.deckLink.p, IID_IDeckLinkInput);
        d.modes = inputModes(in.p, &d.tenBit);
        if (auto attrs = query<IDeckLinkProfileAttributes>(c.deckLink.p, IID_IDeckLinkProfileAttributes)) {
            DlBool detects = false;
            int64_t channels = 2;
            attrs->GetFlag(BMDDeckLinkSupportsInputFormatDetection, &detects);
            attrs->GetInt(BMDDeckLinkMaximumAudioChannels, &channels);
            d.detects = detects != 0;
            d.audioChannels = int(channels);
        }
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<st2110::Input::FrameSource> openDeckLinkInput(const DeckLinkInputOptions& o, std::string* error) {
    comHere();
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return nullptr;
    };
    if (const auto a = api(); !a->ok) return fail(a->error);
    std::vector<Card> found = cards(true);
    if (found.empty()) return fail("No DeckLink device with an input is connected");
    Card* pick = o.device.empty() ? &found.front() : nullptr;
    for (Card& c : found)
        if (!pick && (c.id == o.device || c.name == o.device)) pick = &c;
    if (!pick && !o.device.empty() && std::all_of(o.device.begin(), o.device.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        for (Card& c : found)
            if (!pick && c.id.rfind(o.device + ":", 0) == 0) pick = &c;
    if (!pick) {
        std::string names;
        for (const Card& c : found) names += (names.empty() ? "" : ", ") + c.id;
        return fail("No DeckLink input \"" + o.device + "\" (there are " + names + ")");
    }
    auto source = std::make_unique<DeckLinkSource>();
    if (!source->start(std::move(pick->deckLink), o, error)) return nullptr;
    return source;
}

}  // namespace montage::output

#else

namespace montage::output {

namespace {

class DeckLinkBackend : public Backend {
public:
    std::string name() const override { return "DeckLink"; }
    bool available(std::string* why) override {
        if (why) *why = "DeckLink cards are not supported on this system";
        return false;
    }
    std::vector<Device> devices() override { return {}; }
    bool open(const Device&, const Mode&, const Signal&, int, int, std::string* error) override {
        available(error);
        return false;
    }
    bool send(const VideoFrame&, const Audio&) override { return false; }
    void close() override {}
};

}  // namespace

std::shared_ptr<Backend> makeDeckLinkBackend() { return std::make_shared<DeckLinkBackend>(); }

bool anyDeckLinkInput() { return false; }

std::vector<DeckLinkInputDevice> deckLinkInputs(std::string* why) {
    if (why) *why = "DeckLink cards are not supported on this system";
    return {};
}

std::unique_ptr<st2110::Input::FrameSource> openDeckLinkInput(const DeckLinkInputOptions&, std::string* error) {
    if (error) *error = "DeckLink cards are not supported on this system";
    return nullptr;
}

}  // namespace montage::output

#endif
