#include "Capture.h"

#include "audio/Ltc.h"
#include "core/Cea708.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <utility>
#include <vector>

#include <QFile>

#include "render/ColorSpace.h"
#include "render/BroadcastMxf.h"
#include "render/DeckLinkInput.h"
#include "render/Moq.h"
#include "render/St2110Receive.h"
#include "JpegXs.h"
#include "WhipEndpoint.h"

#ifdef MONTAGE_WITH_OMT
#include "Omt.h"
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/timecode.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#ifdef MONTAGE_WITH_AVDEVICE
#include <libavdevice/avdevice.h>
#endif
}

namespace montage {

namespace {

using Clock = std::chrono::steady_clock;

struct Codec {
    const char* id;
    const char* name;
    const char* encoder;
    const char* profile;
    AVPixelFormat pix;
};
const Codec kCodecs[] = {
    {"prores_proxy", "ProRes 422 Proxy", "prores_ks", "proxy", AV_PIX_FMT_YUV422P10LE},
    {"prores_lt", "ProRes 422 LT", "prores_ks", "lt", AV_PIX_FMT_YUV422P10LE},
    {"prores", "ProRes 422", "prores_ks", "standard", AV_PIX_FMT_YUV422P10LE},
    {"prores_hq", "ProRes 422 HQ", "prores_ks", "hq", AV_PIX_FMT_YUV422P10LE},
    {"dnxhr_lb", "DNxHR LB", "dnxhd", "dnxhr_lb", AV_PIX_FMT_YUV422P},
    {"dnxhr_sq", "DNxHR SQ", "dnxhd", "dnxhr_sq", AV_PIX_FMT_YUV422P},
    {"dnxhr_hq", "DNxHR HQ", "dnxhd", "dnxhr_hq", AV_PIX_FMT_YUV422P},
    {"dnxhr_hqx", "DNxHR HQX (10-bit)", "dnxhd", "dnxhr_hqx", AV_PIX_FMT_YUV422P10LE},
    // (FFmpeg's raw "encoder" hands each picture to SVT-JPEG-XS, which media/JpegXs.h's writer codes into MXF)
    {"jpeg_xs", "JPEG XS (10-bit 4:2:2, MXF)", "rawvideo", "", AV_PIX_FMT_YUV422P10LE},
};

bool isJpegXs(const std::string& id) { return id == "jpeg_xs"; }

const Codec* findCodec(const std::string& id) {
    for (const Codec& c : kCodecs)
        if (id == c.id) return &c;
    return nullptr;
}

std::string avError(int err) {
    char b[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, b, sizeof b);
    return b;
}

bool endsWith(const std::string& s, const char* tail) {
    const size_t n = std::char_traits<char>::length(tail);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) != tail[i]) return false;
    return true;
}

// A packet read from one of the inputs (null: that input ended, with `error` when it failed); an Open Media Transport
// feed's frames come as they are, with an empty packet for their size.
struct Item {
    int input = 0;
    double arrived = 0;  // (captureClock())
    AVPacket* packet = nullptr;
    std::string error;
#ifdef MONTAGE_WITH_OMT
    std::shared_ptr<omt::Frame> omt;
#endif
    std::shared_ptr<st2110::InputFrame> st2110;  // an ST 2110 frame, its sound and ancillary data with it
};

// An Open Media Transport source: "omt" as the device, or an omt:// URL.
int64_t itemBytes(const Item& i) {
#ifdef MONTAGE_WITH_OMT
    if (i.omt) return int64_t(i.omt->data.size());
#endif
    if (i.st2110) return int64_t(i.st2110->picture.samples.size() * 2 + i.st2110->audio.size() * 4);
    return i.packet ? i.packet->size : 0;
}
bool hasData(const Item& i) {
#ifdef MONTAGE_WITH_OMT
    if (i.omt) return true;
#endif
    return i.packet != nullptr || i.st2110 != nullptr;
}

bool isOmt(const CaptureSource& src) {
    return src.device == "omt" || (src.device.empty() && src.url.size() > 6 &&
                                   std::equal(src.url.begin(), src.url.begin() + 6, "omt://", [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; }));
}

// SMPTE ST 2110 streams: "st2110" as the device (the URL their SDP files, or SDP text), or a URL of an .sdp file that
// describes ST 2110-20 video.
bool isSt2110(const CaptureSource& src) {
    if (src.device == "st2110") return true;
    if (!src.device.empty() || !endsWith(src.url, ".sdp")) return false;
    QFile f(QString::fromStdString(src.url));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray text = f.read(1 << 16);
    return text.contains("raw/90000") && text.contains("SMPTE2110");
}

// The streams the SDP files (apart by ';' or new lines) or SDP text describe: each session parsed by itself.
std::vector<st2110::SdpStream> st2110Streams(const std::string& url, std::string* error) {
    std::vector<std::string> sessions;
    auto split = [&](const std::string& text) {
        // (sessions begin at their "v=" lines)
        std::string cur;
        size_t at = 0;
        while (at < text.size()) {
            const size_t nl = text.find('\n', at);
            const std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at + 1);
            at = nl == std::string::npos ? text.size() : nl + 1;
            if (line.rfind("v=", 0) == 0 && !cur.empty()) sessions.push_back(cur), cur.clear();
            cur += line;
        }
        if (!cur.empty()) sessions.push_back(cur);
    };
    const auto start = url.find_first_not_of(" \t\r\n");
    if (start != std::string::npos && url.compare(start, 2, "v=") == 0) {
        split(url);
    } else {
        std::string part;
        for (size_t i = 0; i <= url.size(); ++i) {
            if (i < url.size() && url[i] != ';' && url[i] != '\n') {
                part += url[i];
                continue;
            }
            const auto a = part.find_first_not_of(" \t\r"), b = part.find_last_not_of(" \t\r");
            part = a == std::string::npos ? std::string() : part.substr(a, b - a + 1);
            if (!part.empty()) {
                QFile f(QString::fromStdString(part));
                if (!f.open(QIODevice::ReadOnly) || f.size() > (1 << 20)) {
                    if (error) *error = "Cannot read the SDP file " + part;
                    return {};
                }
                split(f.readAll().toStdString());
            }
            part.clear();
        }
    }
    std::vector<st2110::SdpStream> out;
    for (const std::string& sdp : sessions) {
        const auto found = st2110::parseSdp(sdp, error);
        if (found.empty()) return {};
        out.insert(out.end(), found.begin(), found.end());
    }
    if (out.empty() && error) *error = "No SDP was given";
    return out;
}

// An ST 2110 picture as FFmpeg's frame: 4:2:2 8-bit as UYVY, else planar at its depth (RGB as GBR planes, from the
// narrow range ST 2110 sends unless the SDP said full, as FFmpeg takes RGB full).
AVFrame* rasterFrame(const st2110::Raster& r, bool fullRange) {
    const int d = r.depth;
    const bool deep = d > 8;
    AVPixelFormat fmt;
    switch (r.sampling) {
    case st2110::Sampling::Ycc422: fmt = !deep ? AV_PIX_FMT_UYVY422 : d == 10 ? AV_PIX_FMT_YUV422P10LE : AV_PIX_FMT_YUV422P12LE; break;
    case st2110::Sampling::Ycc444: fmt = !deep ? AV_PIX_FMT_YUV444P : d == 10 ? AV_PIX_FMT_YUV444P10LE : AV_PIX_FMT_YUV444P12LE; break;
    default: fmt = !deep ? AV_PIX_FMT_GBRP : d == 10 ? AV_PIX_FMT_GBRP10LE : AV_PIX_FMT_GBRP12LE; break;
    }
    AVFrame* f = av_frame_alloc();
    if (!f) return nullptr;
    f->format = fmt;
    f->width = r.width;
    f->height = r.height;
    if (r.width <= 0 || r.height <= 0 || r.samples.size() < size_t(r.rowSamples()) * size_t(r.height) || av_frame_get_buffer(f, 0) < 0) {
        av_frame_free(&f);
        return nullptr;
    }
    const int top = (1 << d) - 1, black = 16 << (d - 8), span = 219 << (d - 8);
    auto full = [&](uint16_t v) { return uint16_t(std::clamp((int(v) - black) * top / span, 0, top)); };
    auto put = [&](int plane, int y, int x, uint16_t v) {
        uint8_t* row = f->data[plane] + ptrdiff_t(y) * f->linesize[plane];
        if (deep) reinterpret_cast<uint16_t*>(row)[x] = v;  // (FFmpeg's LE formats; Montage's platforms are little-endian)
        else row[x] = uint8_t(v);
    };
    for (int y = 0; y < r.height; ++y) {
        const uint16_t* s = r.row(y);
        if (r.sampling == st2110::Sampling::Ycc422) {
            if (!deep) {
                uint8_t* row = f->data[0] + ptrdiff_t(y) * f->linesize[0];
                for (int i = 0; i < r.width * 2; ++i) row[i] = uint8_t(s[i]);  // (Cb Y Cr Y: UYVY's order)
                continue;
            }
            for (int x = 0; x < r.width / 2; ++x) {
                put(1, y, x, s[4 * x]), put(0, y, 2 * x, s[4 * x + 1]), put(2, y, x, s[4 * x + 2]), put(0, y, 2 * x + 1, s[4 * x + 3]);
            }
        } else if (r.sampling == st2110::Sampling::Ycc444) {
            for (int x = 0; x < r.width; ++x) put(1, y, x, s[3 * x]), put(0, y, x, s[3 * x + 1]), put(2, y, x, s[3 * x + 2]);
        } else {
            for (int x = 0; x < r.width; ++x) {
                const uint16_t R = s[3 * x], G = s[3 * x + 1], B = s[3 * x + 2];
                put(0, y, x, fullRange ? G : full(G)), put(1, y, x, fullRange ? B : full(B)), put(2, y, x, fullRange ? R : full(R));
            }
        }
    }
    f->color_range = r.sampling == st2110::Sampling::Rgb ? AVCOL_RANGE_JPEG : fullRange ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    return f;
}

}  // namespace

struct Recorder::State {
    CaptureSettings settings;
    std::atomic<bool> stopping{false}, running{false};
    mutable std::mutex m;
    CaptureStatus st;
    // Packets from the inputs' readers, and their bytes.
    std::mutex qm;
    std::condition_variable qc;
    std::deque<Item> queue;
    int64_t queuedBytes = 0;
    // When a blocked read gives up (each input's own).
    std::atomic<int64_t> deadline[2] = {0, 0};
    // Whether a file is being recorded now (else the feed is only watched), and another asked for while it runs
    // (recordTo: `next` and the requests made and taken under `m`).
    std::atomic<bool> toFile{false}, switchAsked{false};
    std::optional<CaptureFile> next;
    uint64_t asked = 0, taken = 0;
    std::condition_variable switched;
};

namespace {

// Packets waiting beyond this many bytes: pictures are dropped (whole runs, to the next keyframe) until it halves.
// A recording waits a long way behind before it lets a picture go; a feed only watched (a multiviewer tile) keeps up
// with the feed instead, a few seconds of it at most (and never fewer than four of its pictures: an uncompressed UHD
// picture alone is more than the 32 MB).
constexpr int64_t kQueueBytes = int64_t(512) << 20;
constexpr int64_t kWatchQueueBytes = int64_t(32) << 20;
int64_t queueLimit(const Recorder::State* s, int64_t picture = 0) {
    return s->toFile ? kQueueBytes : std::max(kWatchQueueBytes, 4 * picture);
}

struct Interrupt {
    Recorder::State* s;
    int input;
};

int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

int interrupted(void* opaque) {
    auto* i = static_cast<Interrupt*>(opaque);
    if (i->s->stopping) return 1;
    return nowMs() > i->s->deadline[i->input].load() ? 1 : 0;
}

double captureClockNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace

double captureClock() { return captureClockNow(); }

std::string captionSidecar(const std::string& recording) {
    const size_t slash = recording.find_last_of("/\\"), dot = recording.find_last_of('.');
    return (dot != std::string::npos && (slash == std::string::npos || dot > slash) ? recording.substr(0, dot) : recording) + ".mcc";
}

namespace {

int64_t msFromNow(double seconds) { return nowMs() + int64_t(seconds * 1000); }

// An opened input and its decoders. What the recording needs of its streams is copied out before its reader starts
// (the reader's demuxer may add streams as it goes).
struct Input {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* video = nullptr;
    AVCodecContext* audio = nullptr;
    int videoStream = -1, audioStream = -1;
    // (CaptureSettings::allSound: its other sound streams, each with its decoder and time base; onCue: its SCTE 35)
    struct Extra {
        int stream = -1;
        AVCodecContext* dec = nullptr;
        AVRational tb{1, 1};
        std::string language, title;
    };
    std::vector<Extra> extras;
    int cueStream = -1;
    AVRational cueTb{1, 90000};
    Interrupt irq{};
    AVRational videoTb{1, 1}, audioTb{1, 1}, rate{0, 1};
#ifdef MONTAGE_WITH_OMT
    // An Open Media Transport feed: its receiver, the frames read while it was opened, its sound's channels.
    std::unique_ptr<omt::Receiver> omt;
    std::deque<std::shared_ptr<omt::Frame>> early;
    omt::VmxDecoder vmx;
    int omtChannels = 0;
#endif
    // SMPTE ST 2110 streams: their receiver, the frames read while it was opened, and what the video's SDP said.
    std::unique_ptr<st2110::Input> st2110;
    std::deque<std::shared_ptr<st2110::InputFrame>> early2110;
    st2110::VideoFormat st2110Video;
    int st2110Proxy = 0;  // (ST 2110-22's pictures decoded smaller while the feed is only watched: jpegxs_proxy=)
    bool st2110Full = false;
    int st2110Channels = 0;
    // (a PQ feed's HDR metadata as it last stated it: kept for its pictures until it states it again)
    st2110::HdrMetadata st2110Hdr;
    bool st2110HdrStated = false;
    // A WHIP endpoint's feed (media/WhipEndpoint.h): the endpoint, and what FFmpeg's RTP reader takes it through (the
    // endpoint's description first, then its packets, by custom I/O). The endpoint outlives the reader. A WHEP
    // server's program comes the same way, through a player in the endpoint's place.
    std::unique_ptr<whip::Endpoint> whip;
    std::unique_ptr<whip::Player> whep;
    struct WhipIo {
        whip::Endpoint* endpoint = nullptr;
        whip::Player* player = nullptr;
        Interrupt* irq = nullptr;
        std::string sdp;
        size_t at = 0;
    } whipIo;
    AVIOContext* whipSdp = nullptr;
    AVIOContext* whipPackets = nullptr;
    // A Media over QUIC track (render/Moq.h): its subscriber, and the transport stream it carries read through it
    // by custom I/O. The subscriber outlives the reader.
    std::unique_ptr<moq::Subscriber> moq;
    AVIOContext* moqIo = nullptr;
    bool live() const {
#ifdef MONTAGE_WITH_OMT
        if (omt) return true;
#endif
        if (st2110) return true;
        return fmt != nullptr;
    }
    ~Input() {
        avcodec_free_context(&video);
        avcodec_free_context(&audio);
        for (Extra& e : extras) avcodec_free_context(&e.dec);
        if (fmt) avformat_close_input(&fmt);
        for (AVIOContext** io : {&whipSdp, &whipPackets, &moqIo})
            if (*io) {
                av_freep(&(*io)->buffer);
                avio_context_free(io);
            }
    }
};

AVCodecContext* openDecoder(AVStream* st, std::string* error, bool watchOnly = false) {
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) {
        if (error) *error = std::string("No decoder for ") + avcodec_get_name(st->codecpar->codec_id);
        return nullptr;
    }
    AVCodecContext* c = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(c, st->codecpar);
    c->pkt_timebase = st->time_base;
    // As many threads as there are cores, so HD and UHD feeds keep up; a watched feed (one tile of many) takes a few.
    // (Frame threads too: most feeds are coded without slices, and a UHD one on one thread falls behind.)
    c->thread_count = watchOnly ? 4 : 0;
    c->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if (const int err = avcodec_open2(c, dec, nullptr); err < 0) {
        if (error) *error = "Cannot decode the feed: " + avError(err);
        avcodec_free_context(&c);
    }
    return c;
}

#ifdef MONTAGE_WITH_OMT
// Connects to an Open Media Transport source and waits for its first picture (and, a moment longer, its sound).
bool openOmt(Recorder::State* s, const CaptureSource& src, bool wantVideo, bool wantAudio, Input& in, std::string* error) {
    omt::Receiver::Options o;
    o.video = wantVideo;
    o.audio = wantAudio;
    o.metadata = false;
    o.quality = omt::Quality::High;  // (the best the sender will give)
    o.queue = 64;
    o.connectTimeout = std::min(s->settings.openTimeout, 10.0);
    in.omt = std::make_unique<omt::Receiver>();
    if (!in.omt->open(src.url, o, error)) {
        in.omt.reset();
        return false;
    }
    using namespace std::chrono;
    const auto until = Clock::now() + milliseconds(int64_t(s->settings.openTimeout * 1000));
    auto deadline = until;
    bool picture = !wantVideo;
    while (!s->stopping && Clock::now() < deadline) {
        auto f = std::make_shared<omt::Frame>();
        if (!in.omt->next(*f, 50)) continue;
        if (f->header.type == omt::Video && f->video.codec == omt::kVmx1 && !picture) {
            picture = true;
            if (f->video.rateN > 0 && f->video.rateD > 0) in.rate = {f->video.rateN, f->video.rateD};
            deadline = std::min(until, Clock::now() + milliseconds(500));  // (its sound, a moment longer)
        } else if (f->header.type == omt::Audio && f->audio.codec == omt::kFpa1 && f->audio.channels > 0) {
            in.omtChannels = std::max(in.omtChannels, f->audio.channels);
        }
        in.early.push_back(f);
        if (picture && (!wantAudio || in.omtChannels > 0)) break;
    }
    if (!picture) {
        if (error) *error = s->stopping ? "Stopped" : src.url + " sent no picture";
        in.omt.reset();
        return false;
    }
    in.videoStream = wantVideo ? 0 : -1;
    in.audioStream = wantAudio && in.omtChannels > 0 ? 1 : -1;
    in.videoTb = in.audioTb = {1, 10000000};
    return true;
}
#endif

// Waits for an opened ST 2110 input's first whole frame (`none` the error when none comes), then takes its format.
bool firstSt2110Frame(Recorder::State* s, Input& in, const char* none, std::string* error) {
    const auto until = Clock::now() + std::chrono::milliseconds(int64_t(s->settings.openTimeout * 1000));
    while (!s->stopping && Clock::now() < until) {
        auto f = std::make_shared<st2110::InputFrame>();
        if (!in.st2110->next(*f, 50)) continue;
        in.early2110.push_back(f);
        break;
    }
    if (in.early2110.empty()) {
        if (error) *error = s->stopping ? "Stopped" : none;
        in.st2110.reset();
        return false;
    }
    // (as the first frame came: a source that finds its signal's format has found it by then)
    in.st2110Video = in.st2110->video();
    in.st2110Channels = in.st2110->hasAudio() ? in.st2110->audio().channels : 0;
    in.rate = {in.st2110Video.fps.num, in.st2110Video.fps.den};
    in.videoStream = 0;
    in.audioStream = in.st2110Channels > 0 ? 1 : -1;
    in.videoTb = in.audioTb = {1, 10000000};
    return true;
}

// Joins ST 2110 streams from their SDPs and waits for the first whole frame.
bool openSt2110(Recorder::State* s, const CaptureSource& src, bool wantVideo, bool wantAudio, Input& in, std::string* error) {
    if (!wantVideo) {
        if (error) *error = "ST 2110 streams are recorded as the picture's source, with their own sound";
        return false;
    }
    std::vector<st2110::SdpStream> streams = st2110Streams(src.url, error);
    if (streams.empty()) return false;
    if (!wantAudio) {
        streams.erase(std::remove_if(streams.begin(), streams.end(), [](const st2110::SdpStream& x) { return x.media == "audio"; }), streams.end());
    }
    st2110::InputOptions o;
    auto option = [&](const char* name) {
        const auto it = src.options.find(name);
        return it == src.options.end() ? std::string() : it->second;
    };
    o.interfaceAddress[0] = option("interface");
    o.interfaceAddress[1] = option("interface2");
    // (a sound or data stream joined on interfaces of its own: audio_interface, data_interface and their 2s)
    for (st2110::SdpStream& x : streams) {
        const std::string kind = x.media == "audio" ? "audio_" : x.encoding == "smpte291" || x.encoding == "ST2110-41" ? "data_" : "";
        if (kind.empty()) continue;
        x.interfaceAddress[0] = option((kind + "interface").c_str());
        x.interfaceAddress[1] = option((kind + "interface2").c_str());
    }
    if (const std::string w = option("wait"); !w.empty()) o.waitMs = std::clamp(std::atoi(w.c_str()), 0, 2000);
    // (jpegxs_proxy=half or quarter: ST 2110-22 decoded at that size while the feed is only watched, as a
    // multiviewer's tile needs no more; a recording from the same reception has it at full size again)
    if (const std::string p = option("jpegxs_proxy"); !p.empty())
        in.st2110Proxy = p == "quarter" || p == "2" ? 2 : p == "half" || p == "1" ? 1 : 0;
    o.jpegXsProxy = s->settings.path.empty() ? in.st2110Proxy : 0;
    in.st2110 = std::make_unique<st2110::Input>();
    if (!in.st2110->open(streams, o, error)) {
        in.st2110.reset();
        return false;
    }
    for (const auto& x : streams)
        if (x.encoding == "raw" || x.encoding == "jxsv") in.st2110Full = x.fullRange;
    return firstSt2110Frame(s, in, "No ST 2110 video came (check the SDP's addresses and the network interface)", error);
}

// A Blackmagic DeckLink or UltraStudio card's input: "decklink" as the device (the URL the card: its number, name or
// id, "" the first), or a decklink://<card> URL. Options: mode (a mode's name, "1080i50"; "auto" or none: the signal's,
// where the card finds it), format ("8bit": 8-bit 4:2:2, else 10-bit where the card takes it) and channels (2, 8 or 16).
// Its frames come as an ST 2110 feed's do (render/DeckLinkInput.h).
bool isDeckLink(const CaptureSource& src) {
    if (src.device == "decklink") return true;
    return src.device.empty() && src.url.size() >= 11 &&
           std::equal(src.url.begin(), src.url.begin() + 11, "decklink://", [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; });
}

bool openDeckLink(Recorder::State* s, const CaptureSource& src, bool wantVideo, bool wantAudio, Input& in, std::string* error) {
    if (!wantVideo) {
        if (error) *error = "A DeckLink input is recorded as the picture's source, with its own sound";
        return false;
    }
    auto option = [&](const char* name) {
        const auto it = src.options.find(name);
        return it == src.options.end() ? std::string() : it->second;
    };
    output::DeckLinkInputOptions o;
    o.device = src.device.empty() ? src.url.substr(11) : src.url;
    o.mode = option("mode");
    const std::string format = option("format");
    o.tenBit = !(format == "8bit" || format == "8" || format == "uyvy");
    o.audioChannels = wantAudio ? (option("channels").empty() ? 2 : std::clamp(std::atoi(option("channels").c_str()), 0, 16)) : 0;
    auto source = output::openDeckLinkInput(o, error);
    if (!source) return false;
    in.st2110 = std::make_unique<st2110::Input>();
    in.st2110->open(std::move(source));
    in.st2110Full = false;
    return firstSt2110Frame(s, in, "No picture came from the DeckLink input (check its cable, and its mode)", error);
}

int whipSdpRead(void* opaque, uint8_t* buf, int size) {
    auto* io = static_cast<Input::WhipIo*>(opaque);
    const size_t n = std::min(size_t(std::max(0, size)), io->sdp.size() - io->at);
    if (n == 0) return AVERROR_EOF;
    std::memcpy(buf, io->sdp.data() + io->at, n);
    io->at += n;
    return int(n);
}

// (each read one whole RTP packet, waited for until the recording stops or its reader's patience runs out)
int whipPacketRead(void* opaque, uint8_t* buf, int size) {
    auto* io = static_cast<Input::WhipIo*>(opaque);
    for (;;) {
        if (interrupted(io->irq)) return AVERROR_EXIT;
        const int n = io->player ? io->player->read(buf, size, 100) : io->endpoint->read(buf, size, 100);
        if (n > 0) return n;
        if (n < 0) return AVERROR_EOF;
    }
}

// (the RTP reader's own reports to the sender: libdatachannel's session answers the sender, so these go nowhere)
#if LIBAVFORMAT_VERSION_MAJOR < 61
int whipWrite(void*, uint8_t*, int size) { return size; }
#else
int whipWrite(void*, const uint8_t*, int size) { return size; }
#endif

// Listens as a WHIP endpoint and waits for a sender's pictures (until the recording is stopped, or for the "wait"
// option's seconds), then opens FFmpeg's RTP reader on them. The endpoint's own options (token, certificate, key,
// ice) are not FFmpeg's. A whep:// address plays a WHEP server's program instead (options token, fingerprint, ice
// and wait).
bool openWhipEndpoint(Recorder::State* s, const CaptureSource& src, Input& in, double waitFor, Clock::time_point until, std::string& sdp, std::string* error);
bool openWhipReader(Recorder::State* s, int index, bool wantVideo, Input& in, const std::string& sdp, std::string* error);

bool openWhip(Recorder::State* s, int index, const CaptureSource& src, bool wantVideo, Input& in, std::string* error) {
    double waitFor = 0;
    if (const auto it = src.options.find("wait"); it != src.options.end()) waitFor = std::max(0.0, std::atof(it->second.c_str()));
    const auto until = Clock::now() + std::chrono::milliseconds(int64_t(waitFor * 1000));
    std::string sdp;
    if (whip::isPlayerSource(src.url)) {
        whip::PlayerSettings ps;
        if (!whip::playerSettingsFrom(src.url, src.options, ps, error)) return false;
        in.whep = std::make_unique<whip::Player>();
        if (!in.whep->start(ps, error)) return false;
        // (the server's first picture waited for: 10 seconds unless "wait" says otherwise)
        const auto firstBy = Clock::now() + std::chrono::milliseconds(int64_t((waitFor > 0 ? waitFor : 10.0) * 1000));
        if (!in.whep->waitForMedia(sdp, [s, firstBy] { return s->stopping.load() || Clock::now() > firstBy; }, error)) {
            if (error && s->stopping) *error = "Stopped";
            else if (error && error->rfind("Stopped", 0) == 0) *error = "No picture came from " + ps.url;
            return false;
        }
    } else if (!openWhipEndpoint(s, src, in, waitFor, until, sdp, error)) {
        return false;
    }
    return openWhipReader(s, index, wantVideo, in, sdp, error);
}

bool openWhipEndpoint(Recorder::State* s, const CaptureSource& src, Input& in, double waitFor, Clock::time_point until, std::string& sdp, std::string* error) {
    whip::Settings ws;
    if (!whip::settingsFrom(src.url, src.options, ws, error)) return false;
    if (ws.port == 0) {
        if (error) *error = "A WHIP endpoint's address names its port: whip://host:port/path";
        return false;
    }
    in.whip = std::make_unique<whip::Endpoint>();
    if (!in.whip->start(ws, error)) return false;
    if (!in.whip->waitForMedia(sdp, [s, waitFor, until] { return s->stopping.load() || (waitFor > 0 && Clock::now() > until); }, error)) {
        if (error && s->stopping) *error = "Stopped";
        else if (error && waitFor > 0 && error->rfind("Stopped", 0) == 0) *error = "No sender came to " + in.whip->url();
        return false;
    }
    return true;
}

// FFmpeg's RTP reader on a WHIP endpoint's or WHEP player's packets.
bool openWhipReader(Recorder::State* s, int index, bool wantVideo, Input& in, const std::string& sdp, std::string* error) {
    if (wantVideo && sdp.find("m=video") == std::string::npos) {
        if (error) *error = "The sender sends no picture";
        return false;
    }
    in.irq = {s, index};
    in.whipIo.endpoint = in.whip.get();
    in.whipIo.player = in.whep.get();
    in.whipIo.irq = &in.irq;
    in.whipIo.sdp = sdp;
    constexpr int kSdpBuffer = 4096, kPacketBuffer = 65536;
    auto* b1 = static_cast<unsigned char*>(av_malloc(kSdpBuffer));
    auto* b2 = static_cast<unsigned char*>(av_malloc(kPacketBuffer));
    if (b1) in.whipSdp = avio_alloc_context(b1, kSdpBuffer, 0, &in.whipIo, whipSdpRead, nullptr, nullptr);
    if (b2) in.whipPackets = avio_alloc_context(b2, kPacketBuffer, 1, &in.whipIo, whipPacketRead, whipWrite, nullptr);
    if (!in.whipSdp) av_free(b1);
    if (!in.whipPackets) av_free(b2);
    if (!in.whipSdp || !in.whipPackets) {
        if (error) *error = "Out of memory";
        return false;
    }
    in.fmt = avformat_alloc_context();
    in.fmt->interrupt_callback = {interrupted, &in.irq};
    in.fmt->pb = in.whipSdp;
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "sdp_flags", "custom_io", 0);
    av_dict_set(&opts, "probesize", "1000000", 0);
    av_dict_set(&opts, "analyzeduration", "1000000", 0);
    s->deadline[index] = msFromNow(s->settings.openTimeout);
    const int err = avformat_open_input(&in.fmt, "", av_find_input_format("sdp"), &opts);
    av_dict_free(&opts);
    if (err < 0) {
        in.fmt = nullptr;
        if (error) *error = s->stopping ? "Stopped" : "Cannot read the sender's feed: " + avError(err);
        return false;
    }
    // (the description read, the packets: one whole packet each read, the reader's reports written nowhere)
    in.fmt->pb = in.whipPackets;
    return true;
}

// (a Media over QUIC track's bytes, waited for until the recording stops: -1 from the subscriber is the track's end)
int moqRead(void* opaque, uint8_t* buf, int size) {
    auto* in = static_cast<Input*>(opaque);
    for (;;) {
        if (interrupted(&in->irq)) return AVERROR_EXIT;
        const int n = in->moq->read(buf, size, 100);
        if (n > 0) return n;
        if (n < 0) return AVERROR_EOF;
    }
}

// Subscribes to a Media over QUIC track, moqt://host:port/namespace/track (options fingerprint, the SHA-256 of a
// publisher's certificate of its own making, unless the address gives it; passphrase, the publisher's when it asks
// for one; and wait, the seconds to wait for the publisher's answer, 10 unless given), and opens FFmpeg's transport
// stream reader on what comes.
bool openMoq(Recorder::State* s, int index, const CaptureSource& src, Input& in, std::string* error) {
    moq::SubscriberSettings ms;
    ms.url = src.url;
    if (const auto it = src.options.find("fingerprint"); it != src.options.end()) ms.fingerprint = it->second;
    if (const auto it = src.options.find("passphrase"); it != src.options.end()) ms.passphrase = it->second;
    if (const auto it = src.options.find("wait"); it != src.options.end() && std::atof(it->second.c_str()) > 0)
        ms.timeoutMs = int(std::atof(it->second.c_str()) * 1000);
    in.moq = std::make_unique<moq::Subscriber>();
    if (!in.moq->start(ms, error)) return false;
    in.irq = {s, index};
    constexpr int kBuffer = 188 * 7 * 16;
    auto* buf = static_cast<unsigned char*>(av_malloc(kBuffer));
    if (buf) in.moqIo = avio_alloc_context(buf, kBuffer, 0, &in, moqRead, nullptr, nullptr);
    if (!in.moqIo) {
        av_free(buf);
        if (error) *error = "Out of memory";
        return false;
    }
    in.fmt = avformat_alloc_context();
    in.fmt->interrupt_callback = {interrupted, &in.irq};
    in.fmt->pb = in.moqIo;
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "probesize", "1000000", 0);
    av_dict_set(&opts, "analyzeduration", "1000000", 0);
    s->deadline[index] = msFromNow(s->settings.openTimeout);
    const int err = avformat_open_input(&in.fmt, "", av_find_input_format("mpegts"), &opts);
    av_dict_free(&opts);
    if (err < 0) {
        in.fmt = nullptr;
        if (error) *error = s->stopping ? "Stopped" : "Cannot read the track from " + src.url + ": " + avError(err);
        return false;
    }
    return true;
}

bool openInput(Recorder::State* s, int index, const CaptureSource& src, bool wantVideo, bool wantAudio, Input& in, std::string* error) {
    if (isSt2110(src)) return openSt2110(s, src, wantVideo, wantAudio, in, error);
    if (isDeckLink(src)) return openDeckLink(s, src, wantVideo, wantAudio, in, error);
#ifdef MONTAGE_WITH_OMT
    if (isOmt(src)) return openOmt(s, src, wantVideo, wantAudio, in, error);
#else
    if (isOmt(src)) {
        if (error) *error = "This build has no Open Media Transport";
        return false;
    }
#endif
    const bool whipFeed = src.device.empty() && (whip::isSource(src.url) || whip::isPlayerSource(src.url));
    if (whipFeed && !openWhip(s, index, src, wantVideo, in, error)) return false;
    const bool moqFeed = src.device.empty() && moq::isAddress(src.url);
    if (moqFeed && !openMoq(s, index, src, in, error)) return false;
    const AVInputFormat* ifmt = nullptr;
    if (!whipFeed && !moqFeed && !src.device.empty()) {
#ifdef MONTAGE_WITH_AVDEVICE
        ifmt = av_find_input_format(src.device.c_str());
#endif
        if (!ifmt) {
            if (error) *error = "This build cannot open " + src.device + " devices";
            return false;
        }
    }
    if (!whipFeed && !moqFeed) {
        AVDictionary* opts = nullptr;
        for (const auto& [k, v] : src.options) av_dict_set(&opts, k.c_str(), v.c_str(), 0);
        // (a stream starts sooner when its format is found from a little of it)
        if (src.device.empty()) {
            if (!av_dict_get(opts, "probesize", nullptr, 0)) av_dict_set(&opts, "probesize", "1000000", 0);
            if (!av_dict_get(opts, "analyzeduration", nullptr, 0)) av_dict_set(&opts, "analyzeduration", "1000000", 0);
        }
        in.fmt = avformat_alloc_context();
        in.irq = {s, index};
        in.fmt->interrupt_callback = {interrupted, &in.irq};
        // Devices are read without blocking (their reads do not look at the interrupt), so stopping is never held up.
        if (!src.device.empty()) in.fmt->flags |= AVFMT_FLAG_NONBLOCK;
        s->deadline[index] = msFromNow(s->settings.openTimeout);
        const int opened = avformat_open_input(&in.fmt, src.url.c_str(), ifmt, &opts);
        av_dict_free(&opts);
        if (opened < 0) {
            in.fmt = nullptr;
            if (error) *error = s->stopping ? "Stopped" : "Cannot open " + src.url + ": " + avError(opened);
            return false;
        }
    }
    s->deadline[index] = msFromNow(s->settings.openTimeout);
    int err = 0;
    if ((err = avformat_find_stream_info(in.fmt, nullptr)) < 0) {
        if (error) *error = "Cannot read " + src.url + ": " + avError(err);
        return false;
    }
    if (wantVideo) in.videoStream = av_find_best_stream(in.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (wantAudio) in.audioStream = av_find_best_stream(in.fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    // (with every sound stream wanted, the first is track 0, or the first marked default: the programme's own sound,
    // as a broadcast lists it, the other languages after)
    if (index == 0 && wantAudio && in.audioStream >= 0 && s->settings.allSound) {
        int first = -1, marked = -1;
        for (unsigned i = 0; i < in.fmt->nb_streams; ++i) {
            const AVStream* st = in.fmt->streams[i];
            if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || !avcodec_find_decoder(st->codecpar->codec_id)) continue;
            if (first < 0) first = int(i);
            if (marked < 0 && (st->disposition & AV_DISPOSITION_DEFAULT)) marked = int(i);
        }
        if (marked >= 0 || first >= 0) in.audioStream = marked >= 0 ? marked : first;
    }
    if (wantVideo && in.videoStream < 0) {
        if (error) *error = src.url + " has no picture";
        return false;
    }
    if (in.videoStream >= 0) {
        AVStream* st = in.fmt->streams[in.videoStream];
        if (!(in.video = openDecoder(st, error, s->settings.path.empty()))) return false;
        in.videoTb = st->time_base;
        in.rate = st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0 ? st->avg_frame_rate : st->r_frame_rate;
        // (a WHIP sender's rate as the endpoint measured it from the pictures' own times: RTP states none)
        if (in.whip && in.whip->frameRate() > 0) in.rate = av_d2q(in.whip->frameRate(), 1001000);
        if (in.whep && in.whep->frameRate() > 0) in.rate = av_d2q(in.whep->frameRate(), 1001000);
    }
    if (in.audioStream >= 0) {
        AVStream* st = in.fmt->streams[in.audioStream];
        if (!(in.audio = openDecoder(st, nullptr))) in.audioStream = -1;
        else in.audioTb = st->time_base;
    }
    for (unsigned i = 0; i < in.fmt->nb_streams; ++i) {
        AVStream* st = in.fmt->streams[i];
        if (int(i) == in.videoStream || int(i) == in.audioStream) continue;
        // (the other sound streams, when all are wanted, and the cue messages, when they are)
        if (index == 0 && wantAudio && in.audioStream >= 0 && s->settings.allSound && st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && in.extras.size() < 15)
            if (AVCodecContext* dec = openDecoder(st, nullptr)) {
                Input::Extra e;
                e.stream = int(i), e.dec = dec, e.tb = st->time_base;
                if (const AVDictionaryEntry* l = av_dict_get(st->metadata, "language", nullptr, 0)) e.language = l->value;
                if (const AVDictionaryEntry* t = av_dict_get(st->metadata, "title", nullptr, 0)) e.title = t->value;
                in.extras.push_back(std::move(e));
                continue;
            }
        if (wantVideo && s->settings.onCue && st->codecpar->codec_id == AV_CODEC_ID_SCTE_35 && in.cueStream < 0) {
            in.cueStream = int(i), in.cueTb = st->time_base;
            continue;
        }
        st->discard = AVDISCARD_ALL;
    }
    return true;
}

std::string timeOfDay(AVRational fps) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    const int ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    const int frame = std::min(int(std::lround(av_q2d(fps))) - 1, int(ms * av_q2d(fps) / 1000));
    char b[32];
    std::snprintf(b, sizeof b, "%02d:%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec, std::max(0, frame));
    return b;
}

// The broadcast rates a feed's rate is taken as when it is within half a percent of one (a rate estimated from
// timestamps, 2997/100, is 30000/1001); MXF records only these.
const AVRational kRates[] = {{24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {48000, 1001}, {48, 1},
                             {50, 1}, {60000, 1001}, {60, 1}, {100, 1}, {120000, 1001}, {120, 1}};

AVRational standardRate(AVRational r, bool* standard) {
    *standard = false;
    if (r.num <= 0 || r.den <= 0) return r;
    for (const AVRational& k : kRates)
        if (std::fabs(av_q2d(r) / av_q2d(k) - 1) < 0.005) {
            *standard = true;
            return k;
        }
    return r;
}

}  // namespace

std::vector<std::pair<std::string, std::string>> captureCodecs() {
    std::vector<std::pair<std::string, std::string>> out;
    for (const Codec& c : kCodecs)
        // (JPEG XS is recorded in MXF, written through bmx)
        if (avcodec_find_encoder_by_name(c.encoder) && (!isJpegXs(c.id) || (jpegXsAvailable() && broadcastMxfAvailable()))) out.push_back({c.id, c.name});
    return out;
}

std::vector<std::string> captureDeviceKinds() {
    std::vector<std::string> out;
#ifdef MONTAGE_WITH_OMT
    if (omt::vmxAvailable()) out.push_back("omt");
#endif
    out.push_back("st2110");
    if (output::anyDeckLinkInput()) out.push_back("decklink");
#ifdef MONTAGE_WITH_AVDEVICE
    avdevice_register_all();
    for (const char* name : {"v4l2", "alsa", "pulse", "avfoundation", "dshow", "lavfi"})
        if (av_find_input_format(name)) out.push_back(name);
#endif
    return out;
}

// ---- LiveFeed.

LiveFeed::LiveFeed(int maxWidth, int maxHeight) : maxWidth_(std::max(16, maxWidth)), maxHeight_(std::max(16, maxHeight)) {}

LiveFeed::~LiveFeed() {
    sws_freeContext(sws_);
    sws_freeContext(fullSws_);
    av_frame_free(&latest_);
}

namespace {

// A picture's size scaled to fit, its shape kept (the pixels' aspect too); never made larger.
void fitted(const AVFrame* f, int maxWidth, int maxHeight, int& w, int& h) {
    const double sar = f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0 ? av_q2d(f->sample_aspect_ratio) : 1.0;
    const double shown = f->width * sar;
    const double k = std::min({1.0, maxWidth / shown, double(maxHeight) / f->height});
    w = std::max(2, int(std::lround(shown * k))), h = std::max(2, int(std::lround(f->height * k)));
}

// BT.2100 PQ or HLG, as the picture states it ("" otherwise).
const char* hdrOf(const AVFrame* f) {
    return f->color_trc == AVCOL_TRC_SMPTE2084 ? "pq" : f->color_trc == AVCOL_TRC_ARIB_STD_B67 ? "hlg" : "";
}

// HDR metadata as FFmpeg's frames carry it (its decoders' side data): the mastering display (primaries R, G, B and
// white in 0.00002 steps, luminance in 0.0001 nits) and the content light levels.
void hdrSideData(AVFrame* f, const st2110::HdrMetadata& m) {
    if (m.display)
        if (AVMasteringDisplayMetadata* d = av_mastering_display_metadata_create_side_data(f)) {
            for (int c = 0; c < 3; ++c)
                for (int k = 0; k < 2; ++k) d->display_primaries[c][k] = av_make_q(int(std::lround(m.primaries[c][k] * 50000)), 50000);
            for (int k = 0; k < 2; ++k) d->white_point[k] = av_make_q(int(std::lround(m.white[k] * 50000)), 50000);
            d->max_luminance = av_make_q(int(std::lround(std::min(m.maxLuminance, 200000.0) * 10000)), 10000);
            d->min_luminance = av_make_q(int(std::lround(std::min(m.minLuminance, 200000.0) * 10000)), 10000);
            d->has_primaries = d->has_luminance = 1;
        }
    if (m.lightLevel)
        if (AVContentLightMetadata* l = av_content_light_metadata_create_side_data(f)) {
            l->MaxCLL = unsigned(std::max(0, m.maxCll));
            l->MaxFALL = unsigned(std::max(0, m.maxFall));
        }
}

// The scaler from a picture to R'G'B' at w by h (8-bit BGRA, or 16-bit RGBA for an HDR picture's code values), kept
// and made again when what it was made for changes.
SwsContext* rgbScaler(SwsContext* sws, int* kept, const AVFrame* f, int w, int h, bool deep) {
    const int key[7] = {f->width, f->height, f->format, w, h, int(f->colorspace) << 8 | int(f->color_range), deep ? 1 : 0};
    if (sws && std::equal(key, key + 7, kept)) return sws;
    sws = sws_getCachedContext(sws, f->width, f->height, AVPixelFormat(f->format), w, h, deep ? AV_PIX_FMT_RGBA64 : AV_PIX_FMT_BGRA, SWS_BILINEAR,
                               nullptr, nullptr, nullptr);
    std::copy(key, key + 7, kept);
    if (sws) {
        const int space = f->colorspace == AVCOL_SPC_BT2020_NCL                                         ? SWS_CS_BT2020
                          : f->colorspace == AVCOL_SPC_SMPTE170M || f->colorspace == AVCOL_SPC_BT470BG ? SWS_CS_ITU601
                                                                                                        : SWS_CS_ITU709;
        const bool full = f->color_range == AVCOL_RANGE_JPEG;
        sws_setColorspaceDetails(sws, sws_getCoefficients(space), full ? 1 : 0, sws_getCoefficients(SWS_CS_ITU709), 1, 0, 1 << 16, 1 << 16);
    }
    return sws;
}

// An HDR picture's R'G'B' code values at w by h.
bool lightOf(SwsContext* sws, const AVFrame* f, int w, int h, Image& out) {
    std::vector<uint16_t> deep(size_t(w) * size_t(h) * 4);
    // (four of each, here and below: the scaler reads them all, whatever the format uses)
    uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(deep.data())};
    const int stride[4] = {w * 8};
    if (sws_scale(sws, f->data, f->linesize, 0, f->height, dst, stride) <= 0) return false;
    out = Image(w, h, Image::Uninitialized{});
    for (int y = 0; y < h; ++y) {
        const uint16_t* in = deep.data() + size_t(y) * size_t(w) * 4;
        float* o = out.row(y);
        for (int x = 0; x < w * 4; x += 4) {
            o[x] = float(in[x]) / 65535.0f, o[x + 1] = float(in[x + 1]) / 65535.0f, o[x + 2] = float(in[x + 2]) / 65535.0f;
            o[x + 3] = 1;
        }
    }
    return true;
}

const ColorSpace& hdrSpace(const char* hdr) { return *findColorSpace(hdr[0] == 'h' ? "rec2100hlg" : "rec2100pq"); }

// An HDR picture's light as an SDR display shows it (its highlights rolled off, as the viewer shows HDR sequences).
QImage sdrView(Image light, const char* hdr) {
    convertColor(light, hdrSpace(hdr), rec709Space());
    QImage img(light.width, light.height, QImage::Format_RGBA8888);
    toRgba8(light, img.bits(), size_t(img.bytesPerLine()));
    return img;
}

}  // namespace

LiveFeed::Now LiveFeed::look() const {
    std::lock_guard lock(m_);
    return now_;
}

std::string LiveFeed::firstTimecode() const {
    std::lock_guard lock(m_);
    return first_;
}

std::string LiveFeed::timecodeAt(int64_t frame) const {
    std::string first;
    AVRational fps;
    {
        std::lock_guard lock(m_);
        first = first_;
        fps = {fpsNum_, fpsDen_};
    }
    AVTimecode tc;
    if (first.empty() || frame < 0 || av_timecode_init_from_string(&tc, fps, first.c_str(), nullptr) < 0) return {};
    char b[AV_TIMECODE_STR_SIZE];
    return av_timecode_make_string(&tc, b, int(std::min<int64_t>(frame, INT32_MAX)));
}

void LiveFeed::begin(const std::string& timecode, int fpsNum, int fpsDen) {
    std::lock_guard lock(m_);
    first_ = timecode;
    fpsNum_ = std::max(1, fpsNum), fpsDen_ = std::max(1, fpsDen);
    // (begun again while it runs, a file begun or ended from the same reception: its picture and levels go on, its
    // pictures numbered from the first again)
    if (now_.running) {
        now_.frame = -1;
        now_.timecode.clear();
    } else {
        now_ = {};
        av_frame_free(&latest_);
    }
    now_.fps = double(fpsNum_) / fpsDen_;
    now_.running = true;
}

void LiveFeed::end() {
    std::lock_guard lock(m_);
    now_.running = false;
}

void LiveFeed::picture(const AVFrame* f) {
    if (!f || f->width <= 0 || f->height <= 0) return;
    // Scaled to fit, its shape kept (the pixels' aspect too), as RGB; an HDR picture as an SDR display shows it.
    const char* hdr = hdrOf(f);
    int w = 0, h = 0;
    // (an HDR picture no larger than a tile: rolling its light off is this thread's work, the recording's; a viewer
    // that shows it larger asks full(), on its own thread)
    fitted(f, *hdr ? std::min(maxWidth_, 640) : maxWidth_, *hdr ? std::min(maxHeight_, 360) : maxHeight_, w, h);
    QImage img;
    {
        // (the scaler, kept for the next picture: this thread alone uses it)
        sws_ = rgbScaler(sws_, swsKey_, f, w, h, *hdr != 0);
        if (!sws_) return;
        if (*hdr) {
            Image light;
            if (!lightOf(sws_, f, w, h, light)) return;
            img = sdrView(std::move(light), hdr);
        } else {
            img = QImage(w, h, QImage::Format_RGB32);
            uint8_t* dst[4] = {img.bits()};
            const int stride[4] = {int(img.bytesPerLine())};
            sws_scale(sws_, f->data, f->linesize, 0, f->height, dst, stride);
        }
    }
    AVFrame* kept = av_frame_clone(f);  // (a reference to its planes: converted only when a viewer asks, full())
    std::lock_guard lock(m_);
    av_frame_free(&latest_);
    latest_ = kept;
    now_.picture = img;
    now_.hdr = hdr;
    now_.frame = f->pts;
    now_.width = f->width, now_.height = f->height;
    ++now_.pictures;
    now_.timecode.clear();
    AVTimecode tc;
    if (!first_.empty() && f->pts >= 0 && av_timecode_init_from_string(&tc, AVRational{fpsNum_, fpsDen_}, first_.c_str(), nullptr) >= 0) {
        char b[AV_TIMECODE_STR_SIZE];
        now_.timecode = av_timecode_make_string(&tc, b, int(std::min<int64_t>(f->pts, INT32_MAX)));
    }
}

namespace {
int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

bool LiveFeed::wholeWanted() const {
    const int64_t asked = wholeAsked_.load();
    return asked != 0 && steadyMs() - asked < 1000;
}

LiveFeed::Full LiveFeed::full(int maxWidth, int maxHeight, int64_t after) const {
    wholeAsked_ = std::max<int64_t>(1, steadyMs());
    Full out;
    AVFrame* f = nullptr;
    {
        std::lock_guard lock(m_);
        if (!latest_ || now_.pictures == after) return out;
        f = av_frame_clone(latest_);
        out.pictures = now_.pictures;
    }
    if (!f) return {};
    out.width = f->width, out.height = f->height;
    int w = 0, h = 0;
    fitted(f, std::max(16, maxWidth), std::max(16, maxHeight), w, h);
    const char* hdr = hdrOf(f);
    bool ok = false;
    {
        std::lock_guard lock(fullM_);
        fullSws_ = rgbScaler(fullSws_, fullKey_, f, w, h, *hdr != 0);
        if (fullSws_ && *hdr) {
            ok = lightOf(fullSws_, f, w, h, out.light);
            out.space = hdrSpace(hdr).id;
            if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA)) {
                const auto* d = reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data);
                if (d->has_luminance && d->max_luminance.den > 0 && d->min_luminance.den > 0)
                    out.masteringMaxNits = std::max(0.0, av_q2d(d->max_luminance)), out.masteringMinNits = std::max(0.0, av_q2d(d->min_luminance));
            }
            if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL)) {
                const auto* l = reinterpret_cast<const AVContentLightMetadata*>(sd->data);
                out.maxCll = l->MaxCLL, out.maxFall = l->MaxFALL;
            }
        } else if (fullSws_) {
            out.picture = QImage(w, h, QImage::Format_RGB32);
            uint8_t* dst[4] = {out.picture.bits()};
            const int stride[4] = {int(out.picture.bytesPerLine())};
            ok = sws_scale(fullSws_, f->data, f->linesize, 0, f->height, dst, stride) > 0;
        }
    }
    av_frame_free(&f);
    return ok ? out : Full{};
}

void LiveFeed::sound(const AVFrame* f) {
    if (!f || f->nb_samples <= 0) return;
    const int ch = f->ch_layout.nb_channels;
    if (ch <= 0 || (f->format != AV_SAMPLE_FMT_S32 && f->format != AV_SAMPLE_FMT_FLT)) return;
    std::vector<float> peak(size_t(ch), 0.0f);
    for (int i = 0; i < f->nb_samples; ++i)
        for (int c = 0; c < ch; ++c) {
            const size_t at = size_t(i) * size_t(ch) + size_t(c);
            const float v = f->format == AV_SAMPLE_FMT_S32 ? std::fabs(float(reinterpret_cast<const int32_t*>(f->data[0])[at]) / 2147483648.0f)
                                                           : std::fabs(reinterpret_cast<const float*>(f->data[0])[at]);
            peak[size_t(c)] = std::max(peak[size_t(c)], v);
        }
    // (a meter's fall: the peak held falls 20 dB a second, so any number of viewers read the same levels)
    const float fall = float(std::pow(10.0, -f->nb_samples / 48000.0));
    std::lock_guard lock(m_);
    if (now_.peaks.size() != peak.size()) now_.peaks.assign(peak.size(), 0.0f);
    for (size_t c = 0; c < peak.size(); ++c) now_.peaks[c] = std::max(now_.peaks[c] * fall, peak[c]);
}

Recorder::Recorder() : s_(std::make_unique<State>()) {}

Recorder::~Recorder() { stop(); }

namespace {

// Whether a feed can be recorded to `file` (or, with no path, watched: `watched`), and why not.
bool recordable(const CaptureFile& file, bool watched, std::string* error) {
    if (!findCodec(file.codec) || !avcodec_find_encoder_by_name(findCodec(file.codec)->encoder)) {
        if (error) *error = "Unknown codec " + file.codec;
        return false;
    }
    if (!(file.path.empty() && watched) && !endsWith(file.path, ".mov") && !endsWith(file.path, ".mxf")) {
        if (error) *error = "Record to a .mov or .mxf file";
        return false;
    }
    if (isJpegXs(file.codec)) {
        if (!jpegXsAvailable()) {
            if (error) *error = "This build of Montage records no JPEG XS (SVT-JPEG-XS)";
            return false;
        }
        if (!file.path.empty() && !endsWith(file.path, ".mxf")) {
            if (error) *error = "JPEG XS records to MXF (ST 2124): name a .mxf file";
            return false;
        }
        if (!(file.jpegXsBpp >= 0.5 && file.jpegXsBpp <= 24)) {
            if (error) *error = "A JPEG XS rate is 0.5 to 24 bits a pixel";
            return false;
        }
    }
    return true;
}

}  // namespace

bool Recorder::start(const CaptureSettings& settings, std::string* error) {
    stop();
    if (!recordable({settings.path, settings.codec, settings.jpegXsBpp, settings.timecode, settings.reel}, bool(settings.live), error)) return false;
    if (settings.video.url.empty() && settings.video.device != "decklink") {  // (a card's input: "" its first card)
        if (error) *error = "Name the feed to record";
        return false;
    }
#ifdef MONTAGE_WITH_AVDEVICE
    avdevice_register_all();
#endif
    s_ = std::make_unique<State>();
    s_->settings = settings;
    s_->running = true;
    s_->toFile = !settings.path.empty();
    s_->st.recording = true;
    s_->st.path = settings.path;
    thread_ = std::thread([this] { run(); });
    return true;
}

bool Recorder::recordTo(const CaptureFile& file, std::string* error, bool wait) {
    if (!s_ || !s_->running) {
        if (error) *error = "The feed has ended";
        return false;
    }
    // (with no file named the reception is held, watched or not, for the file after)
    if (!recordable(file, true, error)) return false;
    std::unique_lock lock(s_->m);
    s_->next = file;
    const uint64_t mine = ++s_->asked;
    s_->switchAsked = true;
    s_->qc.notify_all();
    if (!wait) return true;
    s_->switched.wait(lock, [&] { return s_->taken >= mine || !s_->running; });
    if (s_->taken < mine) {
        if (error) *error = "The feed has ended";
        return false;
    }
    return true;
}

void Recorder::stop() {
    if (!s_) return;
    s_->stopping = true;
    s_->qc.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool Recorder::wait(double seconds) {
    const auto until = Clock::now() + std::chrono::milliseconds(int64_t(seconds * 1000));
    while (s_ && s_->running && Clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (s_ && !s_->running && thread_.joinable()) thread_.join();
    return !s_ || !s_->running;
}

bool Recorder::recording() const { return s_ && s_->running; }

CaptureStatus Recorder::status() const {
    std::lock_guard lock(s_->m);
    CaptureStatus st = s_->st;
    st.recording = s_->running;
    return st;
}

void Recorder::run() {
    State* s = s_.get();
    const CaptureSettings& cs = s->settings;
    // What it records to now: the settings' file, then any recordTo names (from the same reception).
    CaptureFile file{cs.path, cs.codec, cs.jpegXsBpp, cs.timecode, cs.reel};
    const Codec* codec = findCodec(file.codec);
    double seconds = cs.seconds;  // (a set length: the first file's)
    bool switched = false;        // a file (or watching) begun by recordTo
    std::string fatal, warning;
    std::vector<std::thread> readers;
    Input inputs[2];
    AVFormatContext* oc = nullptr;
    AVCodecContext* venc = nullptr;
    AVCodecContext* aenc = nullptr;
    AVStream* vst = nullptr;
    AVStream* ast = nullptr;
    SwsContext* sws = nullptr;
    int swsKey[5] = {0, 0, -1, -1, -1};  // the source size, format, colour space and range sws_ is set for
    SwrContext* swr = nullptr;
    AVChannelLayout swrLayout{};
    int swrFormat = -1, swrRate = 0;
    bool swrFailed = false;
    AVFrame* last = nullptr;  // the latest picture as encoded (repeated for frames missing)
    AVFrame* decoded = av_frame_alloc();
    AVFrame* sound = av_frame_alloc();
    AVPacket* out = av_packet_alloc();
    bool headerWritten = false, fileMade = false, told = false, timedOut = false;
    AVRational fps{25, 1};
    double t0 = 0;               // the first picture's time (seconds, its input's clock), moved on a jump
    int64_t nextFrame = 0;       // the next picture's number in the file
    int64_t nextSample = 0;      // the next sound sample's
    int64_t skipSamples = 0;     // sound that came early, to drop
    bool audioStarted = false;
    double audioBase = 0;        // a sound device's: its first timestamp and the sample it was placed at
    int64_t audioBaseSample = 0;
    bool mov = endsWith(file.path, ".mov");
    bool watchOnly = file.path.empty();
    // JPEG XS: FFmpeg's raw pictures and PCM packets handed to its writer (the muxer FFmpeg's null one).
    bool jxsRecord = isJpegXs(file.codec) && !watchOnly;
    bool jxsCopy = false;  // (an ST 2110-22 feed's codestreams written as they came, each carried as its picture's opaque_ref)
    std::unique_ptr<JxsWriter> jxs;
    AVFrame* jxsPicture = av_frame_alloc();
    std::vector<float> jxsSound;
    int64_t frameLimit = 0;
    bool ranged = cs.fromFrame >= 0;
    int64_t firstLabel = -1;  // a range's first picture's label
    double arrival = 0;       // when the packet being decoded arrived
    // When the video packets arrived, by their timestamp: a decoder that holds pictures back (frame threads, reordering)
    // gives a picture out with a later packet, so it is placed by when its own packet came.
    std::deque<std::pair<int64_t, double>> arrivals;
    std::deque<std::pair<double, double>> delays;  // (a range placed by the clock: recent pictures' arrival and delay)
    int64_t soundEnd = INT64_MAX;  // (once stopped: the pictures' end)
    int width = 0, height = 0;
    // How the recording says its colour is coded: the feed's matrix, primaries and transfer, BT.709's where a feed in
    // BT.709's matrix says nothing of the others. The encoder, every picture given to it and so the file all say the
    // same (a ProRes or DNxHR picture carries its own, which some readers take before the file's).
    int colorSpace = AVCOL_SPC_BT709, colorPrimaries = AVCOL_PRI_BT709, colorTransfer = AVCOL_TRC_BT709;
    bool interlaced = false, topFirst = true;
    std::vector<uint8_t> ccCarried;  // (a dropped picture's caption data, for the next one)
    // ST 2110-41 fast metadata kept beside the recording, a line a frame (a dropped picture's items go with the next).
    std::vector<st2110::FastMetadata> metaCarried;
    std::unique_ptr<QFile> metaFile;
    // The feed's caption data kept beside the recording as it came, every service and channel (captionSidecar).
    std::unique_ptr<QFile> mccFile;
    // The feed's other sound streams in the file too (allSound): each a track of its own, in its language.
    std::vector<AVCodecContext*> xencs;
    std::vector<AVStream*> xsts;
    // The feed's other sound streams (allSound): each converted and placed as the recorded one is.
    struct ExtraPlace {
        SwrContext* swr = nullptr;
        AVChannelLayout in{}, out{};
        int format = -1, rate = 0;
        int64_t next = 0, skip = 0;
        bool started = false;
    };
    std::vector<ExtraPlace> extraPlaces;
    struct CueHeld {
        std::vector<uint8_t> section;
        double time = std::nan("");  // (its stream time, seconds)
    };
    std::vector<CueHeld> cuesHeld;  // (before the first picture)
    // The feed's own time code as it runs: the last one given and the time of the picture it names (only some pictures
    // come with one: a transport stream's once a group), so a file begun between them starts with the feed's.
    std::string tcSeen;
    double tcSeenAt = 0;
    // The feed's own sound of the last two seconds, as it was placed (each stretch with the first picture's time
    // then): a decoder holds pictures back, so sound runs ahead of them, and a file begun from the same reception
    // takes what belongs from its first picture on.
    struct Placed {
        double zero = 0;  // (t0 when it was placed: its first sample's time is zero + pts / 48000)
        AVFrame* sound = nullptr;
    };
    std::deque<Placed> recentSound;
    int64_t recentSamples = 0;
    // Sound that came between a file's end and the next one's first picture (recordTo): placed once that has begun.
    struct Held {
        AVFrame* sound = nullptr;
        bool sameInput = true;
        AVRational tb{1, 1};
        bool afterLoss = false;
    };
    std::deque<Held> heldSound;
    bool afterLoss = false;  // the feed's next sound comes after a loss (st2110::InputFrame::afterLoss): placed at its time
    std::function<bool(AVFrame*, bool, AVRational)> placeSound;  // (putSound, for putPicture)

    auto write = [&](AVCodecContext* enc, AVStream* st, AVFrame* f) -> bool {
        // (a picture that carries the feed's own codestream: written as it is, not coded again)
        if (f && enc == venc && jxs && jxsCopy && f->opaque_ref && !watchOnly) {
            if (cs.onPicture) cs.onPicture(f, fps.num, fps.den);
            if (cs.live) cs.live->picture(f);
            std::string why;
            if (!jxs->writeCodestream(f->opaque_ref->data, f->opaque_ref->size, &why)) {
                fatal = "Cannot write " + file.path + ": " + why;
                return false;
            }
            return true;
        }
        if (f && enc == venc) {
            if (cs.onPicture) cs.onPicture(f, fps.num, fps.den);
            if (cs.live) cs.live->picture(f);
            if (const AVFrameSideData* cc = av_frame_get_side_data(f, AV_FRAME_DATA_A53_CC); cc && cc->size >= 3 && !watchOnly && f->pts >= 0) {
                if (!mccFile) {
                    mccFile = std::make_unique<QFile>(QString::fromStdString(captionSidecar(file.path)));
                    if (mccFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) mccFile->write(QByteArray::fromStdString(mccHeader(Rational{fps.num, fps.den})));
                    else mccFile->setFileName(QString());
                }
                if (mccFile->isOpen()) {
                    std::vector<CcTriplet> list(cc->size / 3);
                    for (size_t i = 0; i < list.size(); ++i) list[i] = {cc->data[i * 3], cc->data[i * 3 + 1], cc->data[i * 3 + 2]};
                    mccFile->write(QByteArray::fromStdString(mccFrame(list, Rational{fps.num, fps.den}, f->pts)));
                }
            }
        } else if (f && enc == aenc) {
            if (cs.onSound) cs.onSound(f);
            if (cs.live) cs.live->sound(f);
        }
        if (watchOnly) return true;  // (watched, not recorded)
        int err = avcodec_send_frame(enc, f);
        if (err < 0 && err != AVERROR_EOF) {
            fatal = "Cannot encode: " + avError(err);
            return false;
        }
        while ((err = avcodec_receive_packet(enc, out)) >= 0) {
            if (jxs) {
                std::string why;
                bool done = true;
                if (enc == venc) {
                    jxsPicture->format = venc->pix_fmt;
                    jxsPicture->width = venc->width;
                    jxsPicture->height = venc->height;
                    done = av_image_fill_arrays(jxsPicture->data, jxsPicture->linesize, out->data, venc->pix_fmt, venc->width, venc->height, 1) >= 0 &&
                           jxs->write(jxsPicture, &why);
                } else {
                    // (24-bit PCM, interleaved, to the writer's samples: exact in a float)
                    const size_t n = size_t(out->size) / 3;
                    jxsSound.resize(n);
                    for (size_t i = 0; i < n; ++i) {
                        const uint8_t* d = out->data + i * 3;
                        jxsSound[i] = float(double(int32_t(uint32_t(d[0]) << 8 | uint32_t(d[1]) << 16 | uint32_t(d[2]) << 24) >> 8) / 8388608.0);
                    }
                    done = jxs->audio(jxsSound.data(), int(n / size_t(std::max(1, enc->ch_layout.nb_channels))), &why);
                }
                av_packet_unref(out);
                if (!done) {
                    fatal = "Cannot write " + file.path + ": " + why;
                    return false;
                }
                continue;
            }
            av_packet_rescale_ts(out, enc->time_base, st->time_base);
            out->stream_index = st->index;
            if ((err = av_interleaved_write_frame(oc, out)) < 0) {
                fatal = "Cannot write " + file.path + ": " + avError(err);
                return false;
            }
        }
        return err == AVERROR(EAGAIN) || err == AVERROR_EOF;
    };
    auto silence = [&](int64_t count) -> bool {
        while (count > 0) {
            AVFrame* quiet = av_frame_alloc();
            quiet->format = aenc->sample_fmt;
            quiet->sample_rate = 48000;
            av_channel_layout_copy(&quiet->ch_layout, &aenc->ch_layout);
            quiet->nb_samples = int(std::min<int64_t>(count, 48000));
            if (av_frame_get_buffer(quiet, 0) < 0) {
                av_frame_free(&quiet);
                return false;
            }
            av_samples_set_silence(quiet->data, 0, quiet->nb_samples, quiet->ch_layout.nb_channels, AVSampleFormat(quiet->format));
            quiet->pts = nextSample;
            nextSample += quiet->nb_samples;
            count -= quiet->nb_samples;
            const bool ok = write(aenc, ast, quiet);
            av_frame_free(&quiet);
            if (!ok) return false;
        }
        return true;
    };

    // The file being recorded finished (its encoders emptied, its end written; `fatal` says what could not be), or one
    // begun and never written to taken away again; what was made for it let go.
    auto endFile = [&] {
        if (headerWritten && !watchOnly) {
            // (a QuickTime file already holds all but the last fragment)
            if (venc) write(venc, vst, nullptr);
            if (aenc) write(aenc, ast, nullptr);
            for (size_t k = 0; k < xencs.size(); ++k)
                if (xencs[k]) write(xencs[k], xsts[k], nullptr);
            const int err = av_write_trailer(oc);
            if (err < 0 && fatal.empty()) fatal = "Cannot finish " + file.path + ": " + avError(err);
            // (JPEG XS: its MXF finished with what was recorded, as a QuickTime file keeps its fragments)
            if (std::string why; jxs && jxs->framesWritten() > 0 && !jxs->finish(&why) && fatal.empty()) fatal = "Cannot finish " + file.path + ": " + why;
        }
        if (oc) {
            if (!(oc->oformat->flags & AVFMT_NOFILE)) avio_closep(&oc->pb);
            avformat_free_context(oc);
            oc = nullptr;
        }
        // (nothing usable: the file begun is taken away again)
        if (fileMade && !headerWritten) QFile::remove(QString::fromStdString(file.path));
        if (metaFile) metaFile->close();
        metaFile.reset();
        if (mccFile) mccFile->close();
        mccFile.reset();
        for (AVCodecContext*& x : xencs) avcodec_free_context(&x);
        xencs.clear();
        xsts.clear();
        vst = ast = nullptr;
        avcodec_free_context(&venc);
        avcodec_free_context(&aenc);
        sws_freeContext(sws);
        sws = nullptr;
        swsKey[2] = -1;
        swr_free(&swr);
        av_channel_layout_uninit(&swrLayout);
        swrFormat = -1, swrRate = 0;
        jxs.reset();
        av_frame_free(&last);
    };
    // What is recorded from the next picture on (begin opens it): `to`, or with no path the feed only watched.
    auto setFile = [&](const CaptureFile& to) {
        file = to;
        codec = findCodec(file.codec);
        mov = endsWith(file.path, ".mov");
        watchOnly = file.path.empty();
        jxsRecord = isJpegXs(file.codec) && !watchOnly;
        jxsCopy = false;
        for (Input& in : inputs)
            if (in.st2110) in.st2110->setJpegXsProxy(watchOnly ? in.st2110Proxy : 0);
        switched = true;
        seconds = 0, frameLimit = 0;
        ranged = false, firstLabel = -1;
        headerWritten = fileMade = told = false;
        nextFrame = nextSample = skipSamples = 0;
        audioStarted = false;
        audioBase = 0, audioBaseSample = 0;
        swrFailed = false;
        ccCarried.clear();
        metaCarried.clear();
        for (ExtraPlace& x : extraPlaces) x.next = x.skip = 0, x.started = false;
        warning.clear();
        s->toFile = !watchOnly;
        std::lock_guard lock(s->m);
        const CaptureStatus was = s->st;
        s->st = {};
        s->st.recording = true;
        s->st.path = file.path;
        // (the feed's own, the same until the next picture says again)
        s->st.width = was.width, s->st.height = was.height, s->st.fps = was.fps, s->st.channels = was.channels;
    };
    // A file begun from the same reception: the sound already placed that belongs from its first picture on (it ran
    // ahead of the pictures) goes in at its start.
    auto carrySound = [&]() -> bool {
        if (!aenc) return true;
        for (const Placed& r : recentSound) {
            const int64_t at = r.sound->pts + int64_t(std::llround((r.zero - t0) * 48000));  // (its first sample's place here)
            const int n = r.sound->nb_samples;
            if (r.sound->ch_layout.nb_channels != aenc->ch_layout.nb_channels || r.sound->format != aenc->sample_fmt || at + n <= nextSample) continue;
            // (only two seconds are kept: further on than that, its times are of another clock, one a feed started again)
            if (at - nextSample > 2 * 48000) continue;
            // (a gap in what was kept, silence there before: silence here too)
            if (at > nextSample && !silence(at - nextSample)) return false;
            const int skip = int(nextSample - at);
            AVFrame* part = av_frame_alloc();
            part->format = r.sound->format;
            part->sample_rate = 48000;
            av_channel_layout_copy(&part->ch_layout, &r.sound->ch_layout);
            part->nb_samples = n - skip;
            bool ok = av_frame_get_buffer(part, 0) >= 0;
            if (ok) {
                av_samples_copy(part->data, r.sound->data, 0, skip, n - skip, part->ch_layout.nb_channels, AVSampleFormat(part->format));
                part->pts = nextSample;
                nextSample += part->nb_samples;
                audioStarted = true;
                ok = write(aenc, ast, part);
            }
            av_frame_free(&part);
            if (!ok) return false;
        }
        return true;
    };

    // A picture's label, for a range by timecode: its own timecode (`exact`), else (with `byClock`) when it arrived.
    bool isDropFrameFeed = cs.labelDropFrame;
    auto labelOf = [&](const AVFrame* f, const Input& in, bool byClock, bool* exact) -> int64_t {
        *exact = false;
        bool standard = false;
        AVRational rate = standardRate(in.rate, &standard);
        if (rate.num <= 0 || rate.den <= 0) rate = {25, 1};
        const int base = int(std::lround(av_q2d(rate)));
        if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_S12M_TIMECODE); sd && sd->size >= 8) {
            const auto* v = reinterpret_cast<const uint32_t*>(sd->data);
            if (v[0] >= 1) {
                char b[AV_TIMECODE_STR_SIZE];
                av_timecode_make_smpte_tc_string2(b, rate, v[1], 0, 0);
                LtcFrame l;
                char sep = ':';
                if (std::sscanf(b, "%d:%d:%d%c%d", &l.hours, &l.minutes, &l.seconds, &sep, &l.frames) == 5 && l.frames < base) {
                    l.dropFrame = sep == ';' && base == 30;
                    isDropFrameFeed = l.dropFrame;
                    *exact = true;
                    return ltcFrameNumber(l, base);
                }
            }
        }
        if (!byClock || !cs.label) return -1;
        double came = arrival;
        for (const auto& [pts, when] : arrivals)
            if (pts == f->pts) came = when;
        // A picture held up on its way (a busy sender, network or machine) arrives late, never early, so taken by when
        // it came alone it can be labelled a frame on and the range's first frame passed over (the one before labelled
        // short of it). Placed instead by its own timestamp and the least delay the last two seconds' pictures came
        // with, the pictures' labels run on one by one as their timestamps do.
        if (const int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts; ts != AV_NOPTS_VALUE) {
            const double t = double(ts) * av_q2d(in.videoTb), delay = came - t;
            // (a jump in the feed's clock: what was learnt no longer holds)
            if (!delays.empty() && std::fabs(delay - delays.back().second) > 1) delays.clear();
            delays.emplace_back(came, delay);
            while (delays.front().first < came - 2) delays.pop_front();
            double least = delay;
            for (const auto& d : delays) least = std::min(least, d.second);
            came = t + least;
        }
        return cs.label(came);
    };

    // The rate a feed is recorded at: its own, a broadcast rate when it is within half a percent of one.
    auto rateOf = [](const Input& in, bool* standard) {
        AVRational r = standardRate(in.rate, standard);
        if (r.num <= 0 || r.den <= 0 || av_q2d(r) > 240 || av_q2d(r) < 1) r = {25, 1}, *standard = true;
        return r;
    };
    // The time code a picture carries ("" none, or one that does not fit the rate): SMPTE 12-M, or an MPEG-2 feed's GOP
    // time code (an encoder's own over SRT, RIST, UDP). `next`: it is the following picture's. (FFmpeg's decoder gives a
    // group's time code with the picture it gives out as it reads the group's header: the group's first picture when
    // that is given out at once, as the feed's first is, else the picture before it.)
    auto ownTimecode = [](const AVFrame* f, AVRational rate, bool* next) -> std::string {
        *next = false;
        std::string tc;
        if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_S12M_TIMECODE); sd && sd->size >= 8) {
            const auto* v = reinterpret_cast<const uint32_t*>(sd->data);
            if (v[0] >= 1) {
                char b[AV_TIMECODE_STR_SIZE];
                av_timecode_make_smpte_tc_string2(b, rate, v[1], 0, 0);
                tc = b;
            }
        }
        if (tc.empty())
            if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_GOP_TIMECODE); sd && sd->size >= int(sizeof(int64_t))) {
                int64_t gop = 0;
                std::memcpy(&gop, sd->data, sizeof gop);
                char b[AV_TIMECODE_STR_SIZE];
                tc = av_timecode_make_mpeg_tc_string(b, uint32_t(gop));
                *next = f->pict_type != AV_PICTURE_TYPE_I;
            }
        AVTimecode check;
        if (!tc.empty() && av_timecode_init_from_string(&check, rate, tc.c_str(), nullptr) < 0) tc.clear();
        return tc;
    };

    // Opens the file at the first picture (its size, rate and timecode known then).
    auto begin = [&](const AVFrame* f, Input& in) -> bool {
        bool standard = false;
        fps = rateOf(in, &standard);
        if (!mov && !standard) {
            char b[32];
            std::snprintf(b, sizeof b, "%.3g", av_q2d(fps));
            fatal = std::string("MXF records at the broadcast rates (23.976 to 120 fps); this feed runs at ") + b + " fps: record it to QuickTime";
            return false;
        }
        frameLimit = seconds > 0 ? int64_t(std::llround(seconds * av_q2d(fps))) : 0;
        std::string tc = file.timecode;
        if (ranged) {
            frameLimit = cs.frames > 0 ? cs.fromFrame + cs.frames - firstLabel : 0;
            const int base = int(std::lround(av_q2d(fps)));
            const LtcFrame l = ltcFrameAt(firstLabel, base, base == 30 && fps.den == 1001 && isDropFrameFeed);
            tc = ltcLabel(l);
        }
        if (bool next = false; tc.empty()) {
            tc = ownTimecode(f, fps, &next);
            if (next) tc.clear();  // (the picture after this one's: counted back from, below)
        }
        // (a picture between those that carry it: the last one's, counted on by the feed's clock; the picture before
        // the one it names: a frame back)
        if (const int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
            tc.empty() && !tcSeen.empty() && ts != AV_NOPTS_VALUE) {
            const double on = (double(ts) * av_q2d(in.videoTb) - tcSeenAt) * av_q2d(fps);
            AVTimecode from;
            if (on > -1.5 && on < 86400 * av_q2d(fps) && av_timecode_init_from_string(&from, fps, tcSeen.c_str(), nullptr) >= 0) {
                int64_t frames = std::llround(on);
                // (a frame before midnight's: the day's last)
                if (int64_t(from.start) + frames < 0)
                    frames += int64_t(from.fps) * 86400 - ((from.flags & AV_TIMECODE_FLAG_DROPFRAME) ? int64_t(from.fps / 30) * 2592 : 0);
                char b[AV_TIMECODE_STR_SIZE];
                tc = av_timecode_make_string(&from, b, int(frames));
            }
        }
        if (tc.empty()) tc = timeOfDay(fps);
        if (AVTimecode check; av_timecode_init_from_string(&check, fps, tc.c_str(), nullptr) < 0) {
            char b[32];
            std::snprintf(b, sizeof b, "%.3g", av_q2d(fps));
            fatal = "The timecode " + tc + " does not fit the feed's " + b + " fps";
            return false;
        }
        int err = watchOnly ? 0 : avformat_alloc_output_context2(&oc, nullptr, jxsRecord ? "null" : nullptr, file.path.c_str());
        if (!watchOnly && (err < 0 || !oc)) {
            fatal = "Cannot write " + file.path + ": " + avError(err);
            return false;
        }
        width = f->width, height = f->height;
#ifdef AV_FRAME_FLAG_INTERLACED
        interlaced = (f->flags & AV_FRAME_FLAG_INTERLACED) != 0;
        topFirst = (f->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) != 0;
#else
        interlaced = f->interlaced_frame != 0;
        topFirst = f->top_field_first != 0;
#endif
        if (jxsRecord && (interlaced || width % 2)) {
            fatal = "JPEG XS records progressive pictures an even number of pixels wide: record this feed to ProRes or DNxHR";
            return false;
        }
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(AVPixelFormat(f->format));
        const bool rgb = desc && (desc->flags & AV_PIX_FMT_FLAG_RGB);
        colorSpace = !rgb && f->colorspace != AVCOL_SPC_UNSPECIFIED && f->colorspace != AVCOL_SPC_RGB ? f->colorspace
                     : height >= 720                                                                    ? AVCOL_SPC_BT709
                                                                                                        : AVCOL_SPC_SMPTE170M;
        colorPrimaries = f->color_primaries != AVCOL_PRI_UNSPECIFIED ? f->color_primaries : colorSpace == AVCOL_SPC_BT709 ? AVCOL_PRI_BT709 : AVCOL_PRI_UNSPECIFIED;
        colorTransfer = f->color_trc != AVCOL_TRC_UNSPECIFIED ? f->color_trc : colorSpace == AVCOL_SPC_BT709 ? AVCOL_TRC_BT709 : AVCOL_TRC_UNSPECIFIED;
        const AVCodec* enc = avcodec_find_encoder_by_name(codec->encoder);
        // (watched only: the pictures converted to the codec's format as if recorded, not encoded)
        if (!watchOnly) {
            venc = avcodec_alloc_context3(enc);
            venc->width = width;
            venc->height = height;
            venc->pix_fmt = codec->pix;
            venc->time_base = av_inv_q(fps);
            venc->framerate = fps;
            venc->sample_aspect_ratio = f->sample_aspect_ratio.num > 0 ? f->sample_aspect_ratio : AVRational{1, 1};
            venc->color_primaries = AVColorPrimaries(colorPrimaries);
            venc->color_trc = AVColorTransferCharacteristic(colorTransfer);
            venc->colorspace = AVColorSpace(colorSpace);
            venc->color_range = AVCOL_RANGE_MPEG;
            venc->thread_count = 0;
            venc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
            if (interlaced) {
                venc->field_order = topFirst ? AV_FIELD_TT : AV_FIELD_BB;
                venc->flags |= AV_CODEC_FLAG_INTERLACED_DCT;
            }
            if (*codec->profile) av_opt_set(venc->priv_data, "profile", codec->profile, 0);
            if (oc->oformat->flags & AVFMT_GLOBALHEADER) venc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if ((err = avcodec_open2(venc, enc, nullptr)) < 0) {
                fatal = std::string("Cannot encode ") + codec->name + " at " + std::to_string(width) + "x" + std::to_string(height) + ": " + avError(err);
                return false;
            }
            if (!(vst = avformat_new_stream(oc, nullptr))) {
                fatal = "Out of memory";
                return false;
            }
            avcodec_parameters_from_context(vst->codecpar, venc);
            // The feed's HDR metadata, as its first picture states it, in the file's header: QuickTime's mdcv and
            // clli, MXF's mastering display (the muxers read it from the stream, not from the pictures).
            for (const auto& [from, to] : {std::pair{AV_FRAME_DATA_MASTERING_DISPLAY_METADATA, AV_PKT_DATA_MASTERING_DISPLAY_METADATA},
                                           std::pair{AV_FRAME_DATA_CONTENT_LIGHT_LEVEL, AV_PKT_DATA_CONTENT_LIGHT_LEVEL}})
                if (const AVFrameSideData* sd = av_frame_get_side_data(f, from))
                    if (AVPacketSideData* d = av_packet_side_data_new(&vst->codecpar->coded_side_data, &vst->codecpar->nb_coded_side_data, to, sd->size, 0))
                        std::memcpy(d->data, sd->data, sd->size);
            vst->time_base = venc->time_base;
            vst->avg_frame_rate = fps;
            av_dict_set(&vst->metadata, "timecode", tc.c_str(), 0);
            if (!file.reel.empty()) av_dict_set(&vst->metadata, "reel_name", file.reel.c_str(), 0);
        }
        // Its sound: the video source's, else a sound device of its own (its format known from the first sound).
        const Input& ain = inputs[1].live() ? inputs[1] : inputs[0];
        int sourceChannels = ain.audio ? ain.audio->ch_layout.nb_channels : 0;
#ifdef MONTAGE_WITH_OMT
        if (ain.omt) sourceChannels = ain.omtChannels;
#endif
        if (ain.st2110) sourceChannels = ain.st2110Channels;
        if (ain.audioStream >= 0 && sourceChannels > 0) {
            const AVCodec* pcm = avcodec_find_encoder(AV_CODEC_ID_PCM_S24LE);
            aenc = avcodec_alloc_context3(pcm);
            aenc->sample_fmt = AV_SAMPLE_FMT_S32;
            aenc->sample_rate = 48000;
            const int channels = std::min(16, std::max(1, sourceChannels));
            if (ain.audio && ain.audio->ch_layout.nb_channels == channels && ain.audio->ch_layout.order != AV_CHANNEL_ORDER_UNSPEC)
                av_channel_layout_copy(&aenc->ch_layout, &ain.audio->ch_layout);
            else
                av_channel_layout_default(&aenc->ch_layout, channels);
            aenc->time_base = {1, 48000};
            if (oc && (oc->oformat->flags & AVFMT_GLOBALHEADER)) aenc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if (avcodec_open2(aenc, pcm, nullptr) < 0 || (!watchOnly && !(ast = avformat_new_stream(oc, nullptr)))) {
                // (the picture is recorded without it)
                avcodec_free_context(&aenc);
                warning = "The sound could not be recorded";
            } else if (ast) {
                avcodec_parameters_from_context(ast->codecpar, aenc);
                ast->time_base = aenc->time_base;
            }
        }
        // The feed's other sound streams (allSound), each a track of the file in its language (QuickTime and MXF, not
        // JPEG XS's writer), and the recorded one's language as the feed states it.
        if (aenc && ast && !jxsRecord && cs.allSound && &ain == &inputs[0]) {
            if (ain.fmt && ain.audioStream >= 0)
                if (const AVDictionaryEntry* l = av_dict_get(ain.fmt->streams[ain.audioStream]->metadata, "language", nullptr, 0))
                    av_dict_set(&ast->metadata, "language", l->value, 0);
            const AVCodec* pcm = avcodec_find_encoder(AV_CODEC_ID_PCM_S24LE);
            for (const Input::Extra& e : inputs[0].extras) {
                AVCodecContext* x = avcodec_alloc_context3(pcm);
                AVStream* xs = nullptr;
                if (x) {
                    x->sample_fmt = AV_SAMPLE_FMT_S32;
                    x->sample_rate = 48000;
                    const int n = std::min(8, std::max(1, e.dec ? e.dec->ch_layout.nb_channels : 2));
                    if (e.dec && e.dec->ch_layout.nb_channels == n && e.dec->ch_layout.order != AV_CHANNEL_ORDER_UNSPEC)
                        av_channel_layout_copy(&x->ch_layout, &e.dec->ch_layout);
                    else
                        av_channel_layout_default(&x->ch_layout, n);
                    x->time_base = {1, 48000};
                    if (oc->oformat->flags & AVFMT_GLOBALHEADER) x->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                    if (avcodec_open2(x, pcm, nullptr) < 0 || !(xs = avformat_new_stream(oc, nullptr))) avcodec_free_context(&x);
                }
                if (xs && x) {
                    avcodec_parameters_from_context(xs->codecpar, x);
                    xs->time_base = x->time_base;
                    if (!e.language.empty()) av_dict_set(&xs->metadata, "language", e.language.c_str(), 0);
                    if (!e.title.empty()) av_dict_set(&xs->metadata, "title", e.title.c_str(), 0);
                }
                xencs.push_back(x);
                xsts.push_back(xs);
            }
        }
        // The sound streams named (the recorded one first), before the first picture is given.
        if (cs.onSoundTracks && aenc) {
            std::vector<CaptureSettings::SoundTrack> tracks(1);
            tracks[0].channels = aenc->ch_layout.nb_channels;
            if (ain.fmt && ain.audioStream >= 0) {
                const AVDictionary* md = ain.fmt->streams[ain.audioStream]->metadata;
                if (const AVDictionaryEntry* l = av_dict_get(md, "language", nullptr, 0)) tracks[0].language = l->value;
                if (const AVDictionaryEntry* t = av_dict_get(md, "title", nullptr, 0)) tracks[0].title = t->value;
            }
            if (&ain == &inputs[0])
                for (size_t k = 0; k < inputs[0].extras.size(); ++k) {
                    const Input::Extra& e = inputs[0].extras[k];
                    tracks.push_back({int(k + 1), e.language, e.title, std::min(8, std::max(1, e.dec->ch_layout.nb_channels))});
                }
            cs.onSoundTracks(tracks);
        }
        if (watchOnly) {
            headerWritten = true;  // (begun)
            if (cs.live) cs.live->begin(tc, fps.num, fps.den);
            std::lock_guard lock(s->m);
            s->st.width = width;
            s->st.height = height;
            s->st.fps = av_q2d(fps);
            s->st.timecode = tc;
            s->st.channels = aenc ? aenc->ch_layout.nb_channels : 0;
            return true;
        }
        av_dict_set(&oc->metadata, "timecode", tc.c_str(), 0);
        if (!(oc->oformat->flags & AVFMT_NOFILE)) {
            if ((err = avio_open(&oc->pb, file.path.c_str(), AVIO_FLAG_WRITE)) < 0) {
                fatal = "Cannot write " + file.path + ": " + avError(err);
                return false;
            }
            fileMade = true;
        }
        AVDictionary* mopts = nullptr;
        if (mov) {
            // Fragments half a second long: the file opens while it grows, and a crash keeps what was written. Its
            // moov is written as the first fragment is cut, so HDR metadata that begins in that half second is in it.
            av_dict_set(&mopts, "movflags", "+empty_moov+delay_moov+default_base_moof", 0);
            av_dict_set(&mopts, "frag_duration", "500000", 0);
        }
        err = avformat_write_header(oc, &mopts);
        av_dict_free(&mopts);
        if (err < 0) {
            fatal = "Cannot write " + file.path + ": " + avError(err);
            return false;
        }
        if (jxsRecord) {
            // SVT-JPEG-XS at the rate asked, the feed's colour and timecode stated, its sound beside it in MXF (a mono
            // PCM track a channel).
            JxsWriteSettings xs;
            xs.container = JxsContainer::Mxf;
            xs.encode.width = width;
            xs.encode.height = height;
            xs.encode.depth = 10;
            xs.encode.sampling = JxsSampling::Ycc422;
            xs.encode.bppNum = int(std::lround(file.jpegXsBpp * 1000));
            xs.encode.bppDen = 1000;
            // (an ST 2110-22 feed of the recording's size: its codestreams kept, the file described as they are, and
            // the encoder, for a picture that comes without one, made to match them)
            const st2110::VideoFormat& v = in.st2110Video;
            jxsCopy = !cs.recodeJpegXs && in.st2110 && v.jpegXs() && !v.interlaced && v.width == width && v.height == height;
            if (jxsCopy) {
                xs.encode.depth = v.depth;
                xs.encode.sampling = v.sampling == st2110::Sampling::Ycc422 ? JxsSampling::Ycc422 : v.sampling == st2110::Sampling::Ycc444 ? JxsSampling::Ycc444 : JxsSampling::Rgb;
                xs.encode.bppNum = int(std::lround(v.bpp * 1000));
                xs.fullRange = in.st2110Full;
            }
            xs.fpsNum = fps.num;
            xs.fpsDen = fps.den;
            xs.primaries = int(venc->color_primaries != AVCOL_PRI_UNSPECIFIED ? venc->color_primaries : AVCOL_PRI_BT709);
            xs.transfer = int(venc->color_trc != AVCOL_TRC_UNSPECIFIED ? venc->color_trc : AVCOL_TRC_BT709);
            xs.matrix = int(venc->colorspace);
            xs.timecode = tc;
            xs.dropFrame = tc.find(';') != std::string::npos;
            xs.clipName = file.reel;
            if (aenc) xs.channels = aenc->ch_layout.nb_channels, xs.sampleRate = 48000, xs.bits = 24;
            jxs = std::make_unique<JxsWriter>();
            std::string why;
            if (!jxs->open(file.path, xs, &why)) {
                fatal = "Cannot write " + file.path + ": " + why;
                jxs.reset();
                return false;
            }
        }
        // (fast metadata an earlier recording here kept: not this one's)
        if (!watchOnly) QFile::remove(QString::fromStdString(st2110::fastMetadataSidecar(file.path)));
        if (!watchOnly) QFile::remove(QString::fromStdString(captionSidecar(file.path)));
        headerWritten = true;
        if (cs.live) cs.live->begin(tc, fps.num, fps.den);
        std::lock_guard lock(s->m);
        s->st.width = width;
        s->st.height = height;
        s->st.fps = av_q2d(fps);
        s->st.timecode = tc;
        s->st.channels = aenc ? aenc->ch_layout.nb_channels : 0;
        return true;
    };

    auto putPicture = [&](AVFrame* f, Input& in) -> bool {
        const int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
        if (ts != AV_NOPTS_VALUE) {
            bool standard = false, next = false;
            const AVRational rate = rateOf(in, &standard);
            if (std::string own = ownTimecode(f, rate, &next); !own.empty())
                tcSeen = std::move(own), tcSeenAt = double(ts) * av_q2d(in.videoTb) + (next ? 1 / av_q2d(rate) : 0);
        }
        // A range by timecode: the picture's label, and those before the range passed over. A label from the clock
        // only chooses the first picture (the rest placed by the feed's timestamps, steadier than when they arrived).
        int64_t label = -1;
        bool exact = false;
        if (ranged) {
            label = labelOf(f, in, !headerWritten, &exact);
            if (!headerWritten) {
                if (label < cs.fromFrame || f->decode_error_flags || (f->flags & AV_FRAME_FLAG_CORRUPT)) return true;
                if (cs.frames > 0 && label >= cs.fromFrame + cs.frames) {
                    fatal = "The frames asked for had gone by before the feed was recorded";
                    return false;
                }
                firstLabel = label;
            }
        }
        if (!headerWritten) {
            // (a feed joined between keyframes: its pictures start once they decode whole)
            if (f->decode_error_flags || (f->flags & AV_FRAME_FLAG_CORRUPT)) return true;
            if (!begin(f, in)) {
                if (!switched || watchOnly) return false;
                // A file named while the feed was received that cannot be begun: said, and the feed watched on.
                const std::string path = file.path, why = fatal;
                fatal.clear();
                endFile();
                fatal.clear();
                if (onFileFinished) onFileFinished(path, false, why);
                setFile({});
                if (!begin(f, in)) return false;
            }
            t0 = ts != AV_NOPTS_VALUE ? double(ts) * av_q2d(in.videoTb) : 0;
            if (switched) {
                // (the sound that belongs from this picture on: what was placed already, then what came since)
                bool ok = carrySound();
                std::deque<Held> held;
                held.swap(heldSound);
                const bool own = afterLoss;  // (this picture's own sound's, which comes after these)
                for (Held& h : held) {
                    afterLoss = h.afterLoss;
                    if (ok) ok = placeSound(h.sound, h.sameInput, h.tb);
                    av_frame_free(&h.sound);
                }
                afterLoss = own;
                if (!ok) return false;
            }
            if (cs.onCue)
                for (const CueHeld& c : cuesHeld) cs.onCue(c.section, t0, c.time - t0);
            cuesHeld.clear();
        }
        if (frameLimit > 0 && nextFrame >= frameLimit) {
            timedOut = true;
            return true;
        }
        double t = ts != AV_NOPTS_VALUE ? double(ts) * av_q2d(in.videoTb) : t0 + double(nextFrame) / av_q2d(fps);
        // A jump in the feed's clock (an encoder restarted, a stream switched): taken as going on from here.
        const double late = t - (t0 + double(nextFrame) / av_q2d(fps));
        if (late > 2 || late < -1) t0 = t - double(nextFrame) / av_q2d(fps);
        int64_t at = int64_t(std::llround((t - t0) * av_q2d(fps)));
        if (ranged && exact) at = label - firstLabel;  // (placed by its label)
        const AVFrameSideData* cc = av_frame_get_side_data(f, AV_FRAME_DATA_A53_CC);
        if (at < nextFrame) {
            // (its caption data goes with the next picture: CEA-608 loses characters otherwise)
            if (cc && ccCarried.size() < 4096) ccCarried.insert(ccCarried.end(), cc->data, cc->data + cc->size);
            std::lock_guard lock(s->m);
            ++s->st.dropped;
            return true;
        }
        // The picture in the file's format (at its size, should the feed's change). Watched only, nothing is encoded,
        // so a picture keeps its own size: an ST 2110-22 feed decoded smaller for a tile comes at its whole size again
        // once a viewer shows it whole.
        if (watchOnly) width = f->width, height = f->height;
        const int key[5] = {f->width, f->height, f->format, f->colorspace, f->color_range};
        if (!sws || !std::equal(key, key + 5, swsKey)) {
            sws = sws_getCachedContext(sws, f->width, f->height, AVPixelFormat(f->format), width, height, codec->pix, SWS_BICUBIC, nullptr, nullptr, nullptr);
            if (!sws) {
                fatal = std::string("Cannot convert the feed's pictures (") + av_get_pix_fmt_name(AVPixelFormat(f->format)) + ")";
                return false;
            }
            const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(AVPixelFormat(f->format));
            const bool rgb = desc && (desc->flags & AV_PIX_FMT_FLAG_RGB);
            const int srcSpace = !rgb && f->colorspace != AVCOL_SPC_UNSPECIFIED && f->colorspace != AVCOL_SPC_RGB ? f->colorspace : colorSpace;
            const bool srcFull = rgb || f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P || f->format == AV_PIX_FMT_YUVJ422P ||
                                 f->format == AV_PIX_FMT_YUVJ444P;
            sws_setColorspaceDetails(sws, sws_getCoefficients(srcSpace), srcFull ? 1 : 0, sws_getCoefficients(colorSpace), 0, 0, 1 << 16, 1 << 16);
            std::copy(key, key + 5, swsKey);
        }
        AVFrame* pic = av_frame_alloc();
        pic->format = codec->pix;
        pic->width = width;
        pic->height = height;
        // (as coded: narrow range in the recording's matrix, the feed's pixel shape; a live view reads them)
        pic->colorspace = AVColorSpace(colorSpace);
        pic->color_range = AVCOL_RANGE_MPEG;
        // (the recording's, as the encoder was told: a feed whose pictures say less is not written as "unspecified"
        // in each picture's own header beside a file that says BT.709)
        pic->color_primaries = f->color_primaries != AVCOL_PRI_UNSPECIFIED ? f->color_primaries : AVColorPrimaries(colorPrimaries);
        pic->color_trc = f->color_trc != AVCOL_TRC_UNSPECIFIED ? f->color_trc : AVColorTransferCharacteristic(colorTransfer);
        pic->sample_aspect_ratio = f->sample_aspect_ratio;
        if (av_frame_get_buffer(pic, 0) < 0) {
            av_frame_free(&pic);
            fatal = "Out of memory";
            return false;
        }
        sws_scale(sws, f->data, f->linesize, 0, f->height, pic->data, pic->linesize);
        if (jxsCopy && f->opaque_ref) pic->opaque_ref = av_buffer_ref(f->opaque_ref);
        // (its captions, with any a dropped picture had)
        if ((cc && cc->size > 0) || !ccCarried.empty()) {
            const size_t n = ccCarried.size() + (cc ? cc->size : 0);
            if (AVFrameSideData* d = av_frame_new_side_data(pic, AV_FRAME_DATA_A53_CC, n)) {
                if (!ccCarried.empty()) std::memcpy(d->data, ccCarried.data(), ccCarried.size());
                if (cc && cc->size > 0) std::memcpy(d->data + ccCarried.size(), cc->data, cc->size);
            }
            ccCarried.clear();
        }
        // (its HDR metadata, which a live view takes its peak from; and, in QuickTime, the file header's, where the
        // first picture had none: a feed's ST 2108-1 packets can begin after it, and the moov is written as the first
        // fragment is cut, half a second in. Not MXF's: FFmpeg's muxer fixes its descriptor's tags as the file begins,
        // and aborts on one added later. Nightly 2 Dec)
        for (const auto& [t, inHeader] : {std::pair{AV_FRAME_DATA_MASTERING_DISPLAY_METADATA, AV_PKT_DATA_MASTERING_DISPLAY_METADATA},
                                          std::pair{AV_FRAME_DATA_CONTENT_LIGHT_LEVEL, AV_PKT_DATA_CONTENT_LIGHT_LEVEL}})
            if (const AVFrameSideData* from = av_frame_get_side_data(f, t)) {
                if (AVFrameSideData* d = av_frame_new_side_data(pic, t, from->size)) std::memcpy(d->data, from->data, from->size);
                if (mov && vst && !av_packet_side_data_get(vst->codecpar->coded_side_data, vst->codecpar->nb_coded_side_data, inHeader)) {
                    if (AVPacketSideData* d = av_packet_side_data_new(&vst->codecpar->coded_side_data, &vst->codecpar->nb_coded_side_data, inHeader, from->size, 0))
                        std::memcpy(d->data, from->data, from->size);
#if FF_API_AVSTREAM_SIDE_DATA
                    // (FFmpeg 6's muxer reads the stream's own side data, copied from the parameters' once, at the header)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
                    if (!av_stream_get_side_data(vst, inHeader, nullptr))
                        if (uint8_t* d = av_stream_new_side_data(vst, inHeader, from->size)) std::memcpy(d, from->data, from->size);
#pragma GCC diagnostic pop
#endif
                }
            }
        if (interlaced) {
#ifdef AV_FRAME_FLAG_INTERLACED
            pic->flags |= AV_FRAME_FLAG_INTERLACED | (topFirst ? AV_FRAME_FLAG_TOP_FIELD_FIRST : 0);
#else
            pic->interlaced_frame = 1;
            pic->top_field_first = topFirst;
#endif
        }
        // Missing pictures: the last one again (a second at most at a time; no further than a set length).
        for (int64_t gap = 0; nextFrame < at && gap < int64_t(av_q2d(fps)) + 1 && last && (frameLimit == 0 || nextFrame < frameLimit); ++gap) {
            AVFrame* again = av_frame_clone(last);
            av_frame_remove_side_data(again, AV_FRAME_DATA_A53_CC);  // (its captions were given once)
            again->pts = nextFrame++;
            const bool ok = write(venc, vst, again);
            av_frame_free(&again);
            if (!ok) {
                av_frame_free(&pic);
                return false;
            }
            // (counted as recorded at once: when the last slots before a set length came empty, no picture after them
            // is written to count them)
            std::lock_guard lock(s->m);
            ++s->st.repeated;
            s->st.frames = nextFrame;
            s->st.seconds = double(nextFrame) / av_q2d(fps);
        }
        // (no further than a set length: its sound ends there too)
        nextFrame = std::max(nextFrame, frameLimit > 0 ? std::min(at, frameLimit) : at);
        if (frameLimit > 0 && nextFrame >= frameLimit) {
            av_frame_free(&pic);
            timedOut = true;
            return true;
        }
        pic->pts = nextFrame++;
        AVFrame* e = av_frame_clone(pic);
        const bool ok = write(venc, vst, e);
        av_frame_free(&e);
        av_frame_free(&last);
        last = pic;
        if (!ok) return false;
        {
            std::lock_guard lock(s->m);
            s->st.frames = nextFrame;
            s->st.seconds = double(nextFrame) / av_q2d(fps);
        }
        if (!told && mov && nextFrame > int64_t(av_q2d(fps)) + 1) {
            avio_flush(oc->pb);
            told = true;
            if (onFirstFragment) onFirstFragment();
        }
        if (frameLimit > 0 && nextFrame >= frameLimit) timedOut = true;
        return true;
    };

    auto putSound = [&](AVFrame* f, bool sameInput, AVRational tb) -> bool {
        if (!headerWritten && switched) {
            if (heldSound.size() < 256)
                if (AVFrame* keep = av_frame_clone(f)) heldSound.push_back({keep, sameInput, tb, sameInput && std::exchange(afterLoss, false)});
            return true;
        }
        if (!headerWritten || !aenc) return true;
        const int64_t endSample = std::min(soundEnd, frameLimit > 0 ? int64_t(std::llround(double(frameLimit) / av_q2d(fps) * 48000)) : INT64_MAX);
        if (nextSample >= endSample) return true;
        // (made again should the feed's sound change: a broadcast's 2.0 to 5.1...)
        AVChannelLayout layout{};
        if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || f->ch_layout.nb_channels <= 0)
            av_channel_layout_default(&layout, std::max(1, f->ch_layout.nb_channels));
        else
            av_channel_layout_copy(&layout, &f->ch_layout);
        if (!swr || f->format != swrFormat || f->sample_rate != swrRate || av_channel_layout_compare(&layout, &swrLayout) != 0) {
            swr_free(&swr);
            av_channel_layout_uninit(&swrLayout);
            av_channel_layout_copy(&swrLayout, &layout);
            swrFormat = f->format, swrRate = f->sample_rate;
            swr_alloc_set_opts2(&swr, &aenc->ch_layout, aenc->sample_fmt, 48000, &layout, AVSampleFormat(f->format), f->sample_rate, 0, nullptr);
            const int outChannels = aenc->ch_layout.nb_channels;
            if (swr && layout.nb_channels > outChannels) {
                // (more than 16: the first 16, each as it is)
                std::vector<double> matrix(size_t(outChannels) * size_t(layout.nb_channels), 0.0);
                for (int c = 0; c < outChannels; ++c) matrix[size_t(c) * size_t(layout.nb_channels) + size_t(c)] = 1.0;
                swr_set_matrix(swr, matrix.data(), layout.nb_channels);
            }
            if (swr && swr_init(swr) < 0) swr_free(&swr);
            if (!swr && !swrFailed) {
                swrFailed = true;
                if (warning.empty()) warning = "Some of the sound could not be converted";
            }
        }
        av_channel_layout_uninit(&layout);
        if (!swr || f->sample_rate <= 0) return true;
        const int outCount = swr_get_out_samples(swr, f->nb_samples);
        if (outCount <= 0) return true;
        sound->format = aenc->sample_fmt;
        sound->sample_rate = 48000;
        av_channel_layout_copy(&sound->ch_layout, &aenc->ch_layout);
        sound->nb_samples = outCount;
        if (av_frame_get_buffer(sound, 0) < 0) return false;
        const int n = swr_convert(swr, sound->data, outCount, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
        if (n <= 0) {
            av_frame_unref(sound);
            return true;
        }
        sound->nb_samples = n;
        // Where it belongs: by its time against the pictures' (the same feed's clock), or a sound device's against its
        // own first sound's, placed where the picture had got to then.
        const int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
        const double t = ts != AV_NOPTS_VALUE ? double(ts) * av_q2d(tb) : std::nan("");
        int64_t expected = nextSample;
        if (!audioStarted && !sameInput) {
            audioBase = std::isnan(t) ? 0 : t;
            audioBaseSample = int64_t(std::llround(double(nextFrame) / av_q2d(fps) * 48000));
        }
        if (!std::isnan(t)) expected = sameInput ? int64_t(std::llround((t - t0) * 48000)) : audioBaseSample + int64_t(std::llround((t - audioBase) * 48000));
        // (a sound device's sound, arriving late by its latency, belongs that much earlier; the feed's own sound keeps
        // its times, and sound without times is moved once, at its start)
        if (!sameInput && (!std::isnan(t) || !audioStarted)) expected -= int64_t(std::llround(std::clamp(cs.soundLatency, 0.0, 2.0) * 48000));
        const int64_t diff = expected - nextSample;
        const bool lossBefore = sameInput && std::exchange(afterLoss, false);
        if (lossBefore && audioStarted && !std::isnan(t) && std::llabs(diff) < 96000) {
            // (exactly there, as at the start: a gap of a frame or two is no jitter, and left be it would put all the
            // sound after it that much early. What was still to be dropped of sound that came early is worked out anew:
            // it was counted with no gap in what followed.)
            if (diff > 0 && !silence(std::min<int64_t>(diff, endSample - nextSample))) {
                av_frame_unref(sound);
                return false;
            }
            skipSamples = std::max<int64_t>(0, -diff);
        } else if (!audioStarted || (std::llabs(diff) > 4800 && std::llabs(diff) < 96000)) {
            // (exactly at the start; after it, gaps and overlaps of more than a tenth of a second, so jitter is left be;
            // past two seconds a jump in the clock, which the pictures take up)
            if (diff > 0 && !silence(std::min<int64_t>(diff, std::min<int64_t>(48000 * 10, endSample - nextSample)))) {
                av_frame_unref(sound);
                return false;
            }
            if (diff < 0) skipSamples += -diff;
        }
        audioStarted = true;
        const int skip = int(std::min<int64_t>(skipSamples, n));
        skipSamples -= skip;
        if (skip >= n || nextSample >= endSample) {
            av_frame_unref(sound);
            return true;
        }
        AVFrame* use = sound;
        AVFrame* trimmed = nullptr;
        if (skip > 0) {
            trimmed = av_frame_alloc();
            trimmed->format = sound->format;
            trimmed->sample_rate = 48000;
            av_channel_layout_copy(&trimmed->ch_layout, &sound->ch_layout);
            trimmed->nb_samples = n - skip;
            av_frame_get_buffer(trimmed, 0);
            av_samples_copy(trimmed->data, sound->data, 0, skip, n - skip, sound->ch_layout.nb_channels, AVSampleFormat(sound->format));
            use = trimmed;
        }
        use->nb_samples = int(std::min<int64_t>(use->nb_samples, endSample - nextSample));
        use->pts = nextSample;
        nextSample += use->nb_samples;
        if (sameInput)
            if (AVFrame* keep = av_frame_clone(use)) {
                recentSound.push_back({t0, keep});
                recentSamples += keep->nb_samples;
                while (recentSamples - recentSound.front().sound->nb_samples >= 2 * 48000) {
                    recentSamples -= recentSound.front().sound->nb_samples;
                    av_frame_free(&recentSound.front().sound);
                    recentSound.pop_front();
                }
            }
        const bool ok = write(aenc, ast, use);
        av_frame_free(&trimmed);
        av_frame_unref(sound);
        return ok;
    };

    placeSound = putSound;

    // One of the feed's other sound streams (allSound): converted to 48 kHz planar float and placed by its time
    // against the pictures', as putSound places the recorded one (silence where it is missing, trimmed where it runs
    // early; jitter under a tenth of a second left be), then given to onTrackSound.
    auto putExtra = [&](size_t k, AVFrame* f) -> bool {
        if (!headerWritten || (!cs.onTrackSound && (k >= xencs.size() || !xencs[k])) || k >= extraPlaces.size()) return true;
        ExtraPlace& x = extraPlaces[k];
        const int64_t endSample = std::min(soundEnd, frameLimit > 0 ? int64_t(std::llround(double(frameLimit) / av_q2d(fps) * 48000)) : INT64_MAX);
        if (x.next >= endSample || f->sample_rate <= 0) return true;
        AVChannelLayout layout{};
        if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || f->ch_layout.nb_channels <= 0)
            av_channel_layout_default(&layout, std::max(1, f->ch_layout.nb_channels));
        else
            av_channel_layout_copy(&layout, &f->ch_layout);
        if (!x.swr || f->format != x.format || f->sample_rate != x.rate || av_channel_layout_compare(&layout, &x.in) != 0) {
            swr_free(&x.swr);
            av_channel_layout_uninit(&x.in);
            av_channel_layout_uninit(&x.out);
            av_channel_layout_copy(&x.in, &layout);
            if (layout.nb_channels <= 8) av_channel_layout_copy(&x.out, &layout);
            else av_channel_layout_default(&x.out, 8);
            x.format = f->format, x.rate = f->sample_rate;
            swr_alloc_set_opts2(&x.swr, &x.out, AV_SAMPLE_FMT_FLTP, 48000, &layout, AVSampleFormat(f->format), f->sample_rate, 0, nullptr);
            if (x.swr && layout.nb_channels > 8) {
                std::vector<double> matrix(size_t(8) * size_t(layout.nb_channels), 0.0);
                for (int c = 0; c < 8; ++c) matrix[size_t(c) * size_t(layout.nb_channels) + size_t(c)] = 1.0;
                swr_set_matrix(x.swr, matrix.data(), layout.nb_channels);
            }
            if (x.swr && swr_init(x.swr) < 0) swr_free(&x.swr);
        }
        av_channel_layout_uninit(&layout);
        if (!x.swr) return true;
        bool wrote = true;
        auto give = [&](AVFrame* g) {
            g->pts = x.next;
            x.next += g->nb_samples;
            if (cs.onTrackSound) cs.onTrackSound(int(k + 1), g);
            // (into its own track of the file: 24-bit, interleaved)
            AVCodecContext* enc = k < xencs.size() ? xencs[k] : nullptr;
            if (!enc || watchOnly || g->ch_layout.nb_channels != enc->ch_layout.nb_channels) return;
            AVFrame* pcm = av_frame_alloc();
            pcm->format = AV_SAMPLE_FMT_S32;
            pcm->sample_rate = 48000;
            av_channel_layout_copy(&pcm->ch_layout, &enc->ch_layout);
            pcm->nb_samples = g->nb_samples;
            if (av_frame_get_buffer(pcm, 0) >= 0) {
                const int n = g->ch_layout.nb_channels;
                auto* d = reinterpret_cast<int32_t*>(pcm->data[0]);
                for (int c = 0; c < n; ++c) {
                    const float* src = reinterpret_cast<const float*>(g->extended_data[c]);
                    for (int i = 0; i < g->nb_samples; ++i)
                        d[size_t(i) * size_t(n) + size_t(c)] = int32_t(std::lround(std::clamp(double(src[i]), -1.0, 1.0 - 1.0 / 8388608) * 8388608.0)) * 256;
                }
                pcm->pts = g->pts;
                wrote = write(enc, xsts[k], pcm) && wrote;
            }
            av_frame_free(&pcm);
        };
        auto frameOf = [&](int n) {
            AVFrame* g = av_frame_alloc();
            g->format = AV_SAMPLE_FMT_FLTP;
            g->sample_rate = 48000;
            av_channel_layout_copy(&g->ch_layout, &x.out);
            g->nb_samples = n;
            if (av_frame_get_buffer(g, 0) < 0) av_frame_free(&g);
            return g;
        };
        const int most = swr_get_out_samples(x.swr, f->nb_samples);
        if (most <= 0) return true;
        AVFrame* g = frameOf(most);
        if (!g) return true;
        const int n = swr_convert(x.swr, g->data, most, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
        if (n <= 0) {
            av_frame_free(&g);
            return true;
        }
        g->nb_samples = n;
        const int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
        const double tb = k < inputs[0].extras.size() ? av_q2d(inputs[0].extras[k].tb) : 0;
        const int64_t expected = ts != AV_NOPTS_VALUE ? int64_t(std::llround((double(ts) * tb - t0) * 48000)) : x.next;
        const int64_t diff = expected - x.next;
        if (!x.started || (std::llabs(diff) > 4800 && std::llabs(diff) < 96000)) {
            for (int64_t gap = std::min<int64_t>(diff, std::min<int64_t>(48000 * 10, endSample - x.next)); gap > 0;) {
                AVFrame* quiet = frameOf(int(std::min<int64_t>(gap, 48000)));
                if (!quiet) break;
                av_samples_set_silence(quiet->data, 0, quiet->nb_samples, quiet->ch_layout.nb_channels, AV_SAMPLE_FMT_FLTP);
                gap -= quiet->nb_samples;
                give(quiet);
                av_frame_free(&quiet);
            }
            if (diff < 0) x.skip += -diff;
        }
        x.started = true;
        const int skip = int(std::min<int64_t>(x.skip, n));
        x.skip -= skip;
        if (skip >= n || x.next >= endSample) {
            av_frame_free(&g);
            return true;
        }
        if (skip > 0) {
            for (int c = 0; c < g->ch_layout.nb_channels; ++c) {
                float* d = reinterpret_cast<float*>(g->extended_data[c]);
                std::memmove(d, d + skip, size_t(n - skip) * sizeof(float));
            }
            g->nb_samples = n - skip;
        }
        g->nb_samples = int(std::min<int64_t>(g->nb_samples, endSample - x.next));
        give(g);
        av_frame_free(&g);
        return wrote;
    };
    // A cue message from the feed, given once the recording has begun (its clock known).
    auto putCue = [&](const AVPacket* p, AVRational tb) {
        if (!cs.onCue || !p->data || p->size <= 0) return;
        CueHeld c;
        c.section.assign(p->data, p->data + p->size);
        const int64_t ts = p->pts != AV_NOPTS_VALUE ? p->pts : p->dts;
        if (ts != AV_NOPTS_VALUE) c.time = double(ts) * av_q2d(tb);
        if (!headerWritten) {
            if (cuesHeld.size() < 64) cuesHeld.push_back(std::move(c));
            return;
        }
        cs.onCue(c.section, t0, c.time - t0);
    };

#ifdef MONTAGE_WITH_OMT
    // An Open Media Transport frame: its picture decoded from VMX (16-bit when it was sent so, else 8-bit), with the
    // timecode and colour Montage's senders put in its metadata; its sound from FPA1.
    auto decodeOmt = [&](Item& item, bool soundOnly) -> bool {
        Input& in = inputs[item.input];
        const omt::Frame& f = *item.omt;
        if (f.header.type == omt::Video && !soundOnly && in.videoStream >= 0) {
            const omt::VideoHeader& v = f.video;
            if (v.codec != omt::kVmx1 || !omt::plausible(v) || (v.flags & omt::Preview)) return true;
            const bool deep = (v.flags & omt::HighBitDepth) != 0;
            const int stride = v.width * 2;
            AVBufferRef* buf = av_buffer_alloc(size_t(stride) * size_t(v.height) * (deep ? 2 : 1));
            if (!buf) return true;
            if (!in.vmx.decode(f.data.data(), f.data.size(), v.width, v.height, v.colorSpace, deep ? omt::PictureFormat::P216 : omt::PictureFormat::Uyvy,
                               buf->data, stride)) {
                av_buffer_unref(&buf);
                std::lock_guard lock(s->m);
                ++s->st.dropped;
                return true;
            }
            AVFrame* pic = av_frame_alloc();
            pic->buf[0] = buf;
            pic->format = deep ? AV_PIX_FMT_P216LE : AV_PIX_FMT_UYVY422;
            pic->width = v.width;
            pic->height = v.height;
            pic->data[0] = buf->data;
            pic->linesize[0] = stride;
            if (deep) pic->data[1] = buf->data + size_t(stride) * size_t(v.height), pic->linesize[1] = stride;
            pic->pts = pic->best_effort_timestamp = f.header.timestamp;
            pic->color_range = AVCOL_RANGE_MPEG;
            pic->colorspace = v.colorSpace == 601 ? AVCOL_SPC_SMPTE170M : v.colorSpace == 709 ? AVCOL_SPC_BT709 : AVCOL_SPC_UNSPECIFIED;
            const std::string transfer = omt::xmlAttribute(f.metadata, "transfer"), matrix = omt::xmlAttribute(f.metadata, "matrix");
            if (matrix == "bt_2020") pic->colorspace = AVCOL_SPC_BT2020_NCL;
            else if (matrix == "bt_709") pic->colorspace = AVCOL_SPC_BT709;
            const std::string primaries = omt::xmlAttribute(f.metadata, "primaries");
            pic->color_primaries = primaries == "bt_2020" ? AVCOL_PRI_BT2020 : primaries == "bt_709" ? AVCOL_PRI_BT709 : AVCOL_PRI_UNSPECIFIED;
            pic->color_trc = transfer == "bt_2100_pq" ? AVCOL_TRC_SMPTE2084 : transfer == "bt_2100_hlg" ? AVCOL_TRC_ARIB_STD_B67
                           : transfer == "bt_2020"    ? AVCOL_TRC_BT2020_10
                           : transfer == "bt_709"     ? AVCOL_TRC_BT709
                                                      : AVCOL_TRC_UNSPECIFIED;
            if (v.flags & omt::Interlaced) pic->flags |= AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST;
            if (v.rateN > 0 && v.rateD > 0) in.rate = {v.rateN, v.rateD};
            // (its timecode, as the feed's own: SMPTE 12-M side data, as FFmpeg gives it)
            const std::string tc = omt::xmlAttribute(f.metadata.substr(std::min(f.metadata.size(), f.metadata.find("<montage_timecode"))), "value");
            AVTimecode t;
            if (!tc.empty() && in.rate.num > 0 && av_timecode_init_from_string(&t, in.rate, tc.c_str(), nullptr) >= 0)
                if (AVFrameSideData* sd = av_frame_new_side_data(pic, AV_FRAME_DATA_S12M_TIMECODE, sizeof(uint32_t) * 4)) {
                    auto* w = reinterpret_cast<uint32_t*>(sd->data);
                    w[0] = 1;
                    w[1] = av_timecode_get_smpte_from_framenum(&t, 0);
                    w[2] = w[3] = 0;
                }
            const bool ok = putPicture(pic, in);
            av_frame_free(&pic);
            return ok;
        }
        if (f.header.type == omt::Audio && in.audioStream >= 0) {
            const omt::AudioHeader& a = f.audio;
            if (a.codec != omt::kFpa1 || !omt::plausible(a, f.data.size())) return true;
            std::vector<float> planar(size_t(a.channels) * size_t(a.samplesPerChannel));
            if (!omt::decodeFpa1(f.data.data(), f.data.size(), a.channels, a.samplesPerChannel, a.activeChannels, planar.data())) {
                std::lock_guard lock(s->m);
                ++s->st.dropped;
                return true;
            }
            AVFrame* sound = av_frame_alloc();
            sound->format = AV_SAMPLE_FMT_FLTP;
            sound->sample_rate = a.sampleRate;
            sound->nb_samples = a.samplesPerChannel;
            av_channel_layout_default(&sound->ch_layout, a.channels);
            bool ok = av_frame_get_buffer(sound, 0) >= 0;
            if (ok) {
                for (int c = 0; c < a.channels; ++c)
                    std::memcpy(sound->extended_data[c], planar.data() + size_t(c) * size_t(a.samplesPerChannel), size_t(a.samplesPerChannel) * 4);
                sound->pts = sound->best_effort_timestamp = f.header.timestamp;
                ok = putSound(sound, item.input == 0, in.audioTb);
            }
            av_frame_free(&sound);
            return ok;
        }
        return true;
    };
#endif

    // A signal's format as a person reads it: "1920x1080i, 25 frames a second", its colour where it is not plain SDR.
    auto described = [](const st2110::VideoFormat& v) {
        char b[96];
        std::snprintf(b, sizeof b, "%dx%d%s, %.4g frames a second", v.width, v.height, v.interlaced ? "i" : "p",
                      v.fps.den > 0 ? double(v.fps.num) / double(v.fps.den) : 0.0);
        std::string s = b;
        if (v.tcs != "SDR") s += ", " + v.tcs;
        else if (v.colorimetry != "BT709") s += ", " + v.colorimetry;
        return s;
    };

    // An ST 2110 frame: its picture, with the colour its SDP gave and the time code its ancillary data carried, then its
    // sound (the samples of its own time span).
    auto decodeSt2110 = [&](Item& item, bool soundOnly) -> bool {
        Input& in = inputs[item.input];
        const st2110::InputFrame& f = *item.st2110;
        const int64_t pts = f.ptpNs / 100;
        if (f.afterLoss) afterLoss = true;  // (until a frame with sound: this one may have none)
        // A card's signal that is no longer what it was when the file (or the watching) began: its size, frame rate,
        // fields or colour. One file holds one format, so the recording ends whole at the last picture before, and says
        // so; a feed only watched is watched on as it is now.
        if (f.video && !soundOnly && in.videoStream >= 0) {
            const st2110::VideoFormat was = in.st2110Video, &now = *f.video;
            if (was.width != now.width || was.height != now.height || was.fps != now.fps || was.interlaced != now.interlaced ||
                was.colorimetry != now.colorimetry || was.tcs != now.tcs) {
                in.st2110Video = now;
                in.rate = {now.fps.num, now.fps.den};
                if (headerWritten && (!watchOnly || cs.onPicture)) {
                    warning = "The feed's format changed (from " + described(was) + ", to " + described(now) +
                              "), so the recording ended there. Record again to go on in the new format";
                    timedOut = true;
                    return true;
                }
                // (the card was started again, and its clock with it: the sound kept by the old one's times, and the time
                // code that ran by them, belong to nothing that comes now. Kept, a file begun next would have started
                // with silence as long as the clock went back, and all its sound that late.)
                for (Placed& r : recentSound) av_frame_free(&r.sound);
                recentSound.clear();
                recentSamples = 0;
                for (Held& h : heldSound) av_frame_free(&h.sound);
                heldSound.clear();
                tcSeen.clear();
                if (headerWritten) {
                    endFile();
                    setFile({});
                }
            }
        }
        // (a feed decoded smaller for a tile while it is only watched: at its own size again while a viewer shows it
        // whole, as the Source monitor does a feed taken live; from the next codestream on)
        if (watchOnly && in.st2110Proxy > 0 && in.st2110) in.st2110->setJpegXsProxy(cs.live && cs.live->wholeWanted() ? 0 : in.st2110Proxy);
        // (a picture dropped while the encoder caught up: its sound still goes in)
        // (a picture decoded at a proxy size, from while the feed was only watched, is not recorded)
        const bool proxySized = f.picture.width != in.st2110Video.width;
        AVFrame* pic = !soundOnly && in.videoStream >= 0 && !(proxySized && !watchOnly) ? rasterFrame(f.picture, in.st2110Full) : nullptr;
        // (an ST 2110-22 codestream, for a JPEG XS recording that keeps it)
        if (pic && jxsRecord && !cs.recodeJpegXs && !f.codestream.empty())
            if ((pic->opaque_ref = av_buffer_alloc(f.codestream.size()))) std::memcpy(pic->opaque_ref->data, f.codestream.data(), f.codestream.size());
        if (pic) {
            const st2110::VideoFormat& v = in.st2110Video;
            pic->pts = pic->best_effort_timestamp = pts;
            const bool wide = v.colorimetry == "BT2020" || v.colorimetry == "BT2100";
            pic->colorspace = f.picture.sampling == st2110::Sampling::Rgb ? AVCOL_SPC_RGB : wide ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
            pic->color_primaries = wide ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
            pic->color_trc = v.tcs == "PQ" ? AVCOL_TRC_SMPTE2084 : v.tcs == "HLG" ? AVCOL_TRC_ARIB_STD_B67 : wide ? AVCOL_TRC_BT2020_10 : AVCOL_TRC_BT709;
            if (v.interlaced) pic->flags |= AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST;
            if (f.lostPackets) pic->flags |= AV_FRAME_FLAG_CORRUPT;
            // (a PQ feed's HDR metadata: ST 2108-1 in its ancillary data, else Montage's own ST 2110-41 item, as side
            // data FFmpeg's decoders give an HEVC feed's, for a live view's peak)
            if (v.tcs == "PQ") {
                for (const st2110::AncPacket& a : f.anc)
                    if (st2110::parseHdrMetadata(a, in.st2110Hdr)) in.st2110HdrStated = true;
                for (const st2110::FastMetadata& m : f.metadata)
                    if (st2110::parseHdrItem(m, in.st2110Hdr)) in.st2110HdrStated = true;
                if (in.st2110HdrStated) hdrSideData(pic, in.st2110Hdr);
            }
            // (its time code, as the feed's own: SMPTE 12-M side data, as FFmpeg gives it)
            if (f.hasTimecode)
                if (AVFrameSideData* sd = av_frame_new_side_data(pic, AV_FRAME_DATA_S12M_TIMECODE, sizeof(uint32_t) * 4)) {
                    auto* w = reinterpret_cast<uint32_t*>(sd->data);
                    const auto& t = f.timecode;
                    w[0] = 1;
                    w[1] = av_timecode_get_smpte(in.rate, t.dropFrame ? 1 : 0, t.hours, t.minutes, t.seconds, t.frames);
                    w[2] = w[3] = 0;
                }
            const int64_t before = nextFrame;
            if (!watchOnly && metaCarried.size() < 4096) metaCarried.insert(metaCarried.end(), f.metadata.begin(), f.metadata.end());
            const bool ok = putPicture(pic, in);
            av_frame_free(&pic);
            if (!ok) return false;
            // (its fast metadata at the frame it was recorded as; none kept before the recording starts)
            if (!headerWritten) metaCarried.clear();
            if (nextFrame > before && !metaCarried.empty()) {
                if (!metaFile) {
                    metaFile = std::make_unique<QFile>(QString::fromStdString(st2110::fastMetadataSidecar(file.path)));
                    if (!metaFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) metaFile->setFileName(QString());
                }
                if (metaFile->isOpen()) {
                    const std::string line = st2110::fastMetadataLine(nextFrame - 1, metaCarried) + "\n";
                    metaFile->write(line.data(), qint64(line.size()));
                } else if (warning.empty()) {
                    warning = "The feed's fast metadata could not be written beside the recording";
                }
                metaCarried.clear();
            }
        }
        if (in.audioStream >= 0 && f.channels > 0 && !f.audio.empty()) {
            const st2110::AudioFormat a = in.st2110->audio();
            AVFrame* sound = av_frame_alloc();
            sound->format = AV_SAMPLE_FMT_FLT;
            sound->sample_rate = a.rate;
            sound->nb_samples = int(f.audio.size() / size_t(f.channels));
            av_channel_layout_default(&sound->ch_layout, f.channels);
            bool ok = av_frame_get_buffer(sound, 0) >= 0;
            if (ok) {
                std::memcpy(sound->data[0], f.audio.data(), f.audio.size() * sizeof(float));
                sound->pts = sound->best_effort_timestamp = pts;
                ok = putSound(sound, item.input == 0, in.audioTb);
            }
            av_frame_free(&sound);
            return ok;
        }
        return true;
    };

    // One packet decoded: pictures (unless only sound is wanted now) and sound.
    auto decode = [&](Item& item, bool soundOnly) -> bool {
#ifdef MONTAGE_WITH_OMT
        if (item.omt) return decodeOmt(item, soundOnly);
#endif
        if (item.st2110) return decodeSt2110(item, soundOnly);
        Input& in = inputs[item.input];
        const bool isVideo = item.packet->stream_index == in.videoStream;
        if (isVideo && soundOnly) return true;
        if (item.packet->stream_index == in.cueStream) {
            putCue(item.packet, in.cueTb);
            return true;
        }
        for (size_t k = 0; k < in.extras.size(); ++k) {
            if (in.extras[k].stream != item.packet->stream_index) continue;
            if (item.input != 0 || avcodec_send_packet(in.extras[k].dec, item.packet) < 0) return true;
            bool ok = true;
            while (ok && avcodec_receive_frame(in.extras[k].dec, sound) >= 0) {
                AVFrame* a = av_frame_clone(sound);
                av_frame_unref(sound);
                ok = putExtra(k, a);
                av_frame_free(&a);
            }
            return ok;
        }
        AVCodecContext* dec = isVideo ? in.video : in.audio;
        bool ok = true;
        if (dec && avcodec_send_packet(dec, item.packet) >= 0)
            while (ok && avcodec_receive_frame(dec, isVideo ? decoded : sound) >= 0) {
                if (isVideo) {
                    ok = putPicture(decoded, in);
                    av_frame_unref(decoded);
                    if (timedOut) break;
                } else {
                    AVFrame* a = av_frame_clone(sound);
                    av_frame_unref(sound);
                    ok = putSound(a, item.input == 0, in.audioTb);
                    av_frame_free(&a);
                }
            }
        return ok;
    };

    // Opens the feed (and a sound device of its own), then reads each on a thread of its own.
    bool opened = openInput(s, 0, cs.video, true, !cs.audio, inputs[0], &fatal);
    if (opened && cs.audio) opened = openInput(s, 1, *cs.audio, false, true, inputs[1], &fatal);
    extraPlaces.resize(inputs[0].extras.size());
    if (opened) {
        for (int i = 0; i < 2; ++i) {
            if (inputs[i].st2110) {
                // ST 2110: its frames as the receiver puts them together (dropped when the queue is full).
                readers.emplace_back([s, i, &inputs] {
                    Input& in = inputs[i];
                    const double patience = std::max(5.0, s->settings.openTimeout);
                    int64_t heard = nowMs();
                    while (!s->stopping) {
                        auto f = std::make_shared<st2110::InputFrame>();
                        if (!in.early2110.empty()) {
                            f = in.early2110.front();
                            in.early2110.pop_front();
                        } else if (!in.st2110->next(*f, 100)) {
                            if (nowMs() - heard < int64_t(patience * 1000)) continue;
                            Item item;
                            item.input = i;
                            item.error = "The ST 2110 streams stopped";
                            std::lock_guard lock(s->qm);
                            s->queue.push_back(item);
                            s->qc.notify_all();
                            return;
                        }
                        heard = nowMs();
                        Item item;
                        item.input = i;
                        item.st2110 = f;
                        item.arrived = captureClockNow();
                        std::lock_guard lock(s->qm);
                        if (s->queuedBytes > queueLimit(s, itemBytes(item))) {
                            // (the sound kept, as for other feeds: the picture let go)
                            f->picture = {};
                            if (f->audio.empty()) continue;
                        }
                        s->queuedBytes += itemBytes(item);
                        s->queue.push_back(item);
                        s->qc.notify_all();
                    }
                });
                continue;
            }
#ifdef MONTAGE_WITH_OMT
            if (inputs[i].omt) {
                // An Open Media Transport feed: its frames as they come (pictures dropped when falling behind).
                readers.emplace_back([s, i, &inputs] {
                    Input& in = inputs[i];
                    const double patience = std::max(5.0, s->settings.openTimeout);
                    int64_t heard = nowMs();
                    while (!s->stopping) {
                        auto f = std::make_shared<omt::Frame>();
                        if (!in.early.empty()) {
                            f = in.early.front();
                            in.early.pop_front();
                        } else if (!in.omt->next(*f, 100)) {
                            if (nowMs() - heard < int64_t(patience * 1000)) continue;
                            Item item;
                            item.input = i;
                            item.error = "The feed stopped sending";
                            std::lock_guard lock(s->qm);
                            s->queue.push_back(item);
                            s->qc.notify_all();
                            return;
                        }
                        heard = nowMs();
                        if (f->header.type != omt::Video && f->header.type != omt::Audio) continue;
                        Item item;
                        item.input = i;
                        item.omt = f;
                        item.arrived = captureClockNow();
                        std::lock_guard lock(s->qm);
                        if (f->header.type == omt::Video && s->queuedBytes > queueLimit(s, itemBytes(item))) continue;
                        s->queuedBytes += itemBytes(item);
                        s->queue.push_back(item);
                        s->qc.notify_all();
                    }
                });
                continue;
            }
#endif
            if (!inputs[i].fmt) continue;
            readers.emplace_back([s, i, &inputs] {
                Input& in = inputs[i];
                const double patience = std::max(5.0, s->settings.openTimeout);
                int64_t heard = nowMs();
                bool dropping = false;
                while (!s->stopping) {
                    s->deadline[i] = msFromNow(patience);
                    AVPacket* p = av_packet_alloc();
                    const int err = av_read_frame(in.fmt, p);
                    if (err == AVERROR(EAGAIN)) {
                        // (a device with nothing yet: asked again shortly, given up after a while of nothing)
                        av_packet_free(&p);
                        if (nowMs() - heard < int64_t(patience * 1000)) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            continue;
                        }
                    }
                    Item item;
                    item.input = i;
                    if (err < 0) {
                        av_packet_free(&p);
                        if (!s->stopping && err != AVERROR_EOF)
                            item.error = err == AVERROR(EAGAIN) ? "The feed stopped sending" : "The feed stopped: " + avError(err);
                        std::lock_guard lock(s->qm);
                        s->queue.push_back(item);
                        s->qc.notify_all();
                        return;
                    }
                    heard = nowMs();
                    const bool extra = p->stream_index == in.cueStream ||
                                       std::any_of(in.extras.begin(), in.extras.end(), [&](const Input::Extra& e) { return e.stream == p->stream_index; });
                    if (p->stream_index != in.videoStream && p->stream_index != in.audioStream && !extra) {
                        av_packet_free(&p);
                        continue;
                    }
                    item.packet = p;
                    item.arrived = captureClockNow();
                    std::lock_guard lock(s->qm);
                    if (p->stream_index == in.videoStream) {
                        // Falling behind: pictures dropped, whole runs to the next keyframe (sound never).
                        const int64_t limit = queueLimit(s, p->size);
                        if (s->queuedBytes > limit) dropping = true;
                        else if (dropping && s->queuedBytes < limit / 2 && (p->flags & AV_PKT_FLAG_KEY)) dropping = false;
                        if (dropping) {
                            av_packet_free(&item.packet);
                            continue;
                        }
                    }
                    s->queuedBytes += p->size;
                    s->queue.push_back(item);
                    s->qc.notify_all();
                }
            });
        }
        bool ok = true;
        int ended = 0;
        const int live = inputs[1].live() ? 2 : 1;
        while (ok && !timedOut) {
            // Another file asked for (recordTo), or the feed only watched on: the one being recorded ends at the picture
            // reached, its sound with it, and the next picture begins the new one.
            if (s->switchAsked) {
                CaptureFile to;
                uint64_t request = 0;
                {
                    std::lock_guard lock(s->m);
                    s->switchAsked = false;
                    if (s->next) to = *s->next, request = s->asked;
                    s->next.reset();
                }
                if (request) {
                    const bool recorded = headerWritten && !watchOnly;
                    const std::string path = file.path;
                    if (recorded && aenc)
                        if (const int64_t end = int64_t(std::llround(double(nextFrame) / av_q2d(fps) * 48000)); nextSample < end) silence(end - nextSample);
                    endFile();
                    const std::string problem = fatal, said = warning;
                    fatal.clear();
                    // (told while status() is still that file's)
                    if (recorded && onFileFinished) onFileFinished(path, problem.empty(), problem.empty() ? said : problem);
                    setFile(to);
                    {
                        std::lock_guard lock(s->m);
                        s->taken = request;
                    }
                    s->switched.notify_all();
                }
            }
            Item item;
            {
                std::unique_lock lock(s->qm);
                s->qc.wait_for(lock, std::chrono::milliseconds(200), [&] { return !s->queue.empty() || s->stopping || s->switchAsked; });
                if (s->stopping) break;
                if (s->queue.empty()) continue;
                item = s->queue.front();
                s->queue.pop_front();
                s->queuedBytes -= itemBytes(item);
            }
            if (!hasData(item)) {
                if (!item.error.empty()) {
                    // (a sound device lost: the picture goes on without it)
                    if (item.input == 1) warning = "The sound device stopped:" + item.error.substr(item.error.find(':') + 1);
                    else warning = item.error;
                    std::lock_guard lock(s->m);
                    s->st.warning = warning;
                }
                if (++ended >= live || item.input == 0) break;  // (the picture ended: so does the recording)
                continue;
            }
            arrival = item.arrived;
            if (item.packet && item.packet->stream_index == inputs[item.input].videoStream && item.packet->pts != AV_NOPTS_VALUE) {
                arrivals.emplace_back(item.packet->pts, item.arrived);
                if (arrivals.size() > 64) arrivals.pop_front();
            }
            ok = decode(item, false);
            av_packet_free(&item.packet);
            if (!ok && switched && !watchOnly && headerWritten && fatal.rfind("Cannot write ", 0) == 0) {
                // A file begun while the feed was received (recordTo) that can no longer be written (a full disk, a
                // drive gone): ended with what it holds, said, and the feed watched on.
                const std::string path = file.path, why = fatal;
                endFile();
                fatal.clear();
                if (onFileFinished) onFileFinished(path, false, why);
                setFile({});
                ok = true;
            }
        }
        // Stopped: the sound already read up to the picture's end kept.
        s->stopping = true;
        for (std::thread& t : readers) t.join();
        readers.clear();
        soundEnd = int64_t(std::llround(double(nextFrame) / av_q2d(fps) * 48000));
        while (ok && headerWritten && aenc) {
            Item item;
            {
                std::lock_guard lock(s->qm);
                if (s->queue.empty()) break;
                item = s->queue.front();
                s->queue.pop_front();
            }
            if (hasData(item)) ok = decode(item, true);
            av_packet_free(&item.packet);
        }
        // Pictures and sound end together.
        if (ok && headerWritten && aenc) {
            const int64_t end = int64_t(std::llround(double(nextFrame) / av_q2d(fps) * 48000));
            if (nextSample < end) silence(end - nextSample);
        }
    }
    s->stopping = true;
    for (std::thread& t : readers) t.join();
    {
        std::lock_guard lock(s->qm);
        for (Item& i : s->queue) av_packet_free(&i.packet);
        s->queue.clear();
        s->queuedBytes = 0;
    }
    if (cs.live) cs.live->end();
    // (a feed that never sent a picture, or stopped before a file named since had one: only the first is a failure)
    if (!headerWritten && fatal.empty() && !switched) fatal = warning.empty() ? "No picture came from the feed" : warning;
    endFile();
    for (Placed& r : recentSound) av_frame_free(&r.sound);
    for (Held& h : heldSound) av_frame_free(&h.sound);
    for (ExtraPlace& x : extraPlaces) {
        swr_free(&x.swr);
        av_channel_layout_uninit(&x.in);
        av_channel_layout_uninit(&x.out);
    }
    av_frame_free(&jxsPicture);
    av_frame_free(&decoded);
    av_frame_free(&sound);
    av_packet_free(&out);
    const bool fine = (headerWritten || switched) && (fatal.empty() || fatal == "Stopped");
    {
        std::lock_guard lock(s->m);
        s->st.finished = true;
        s->st.recording = false;
        if (!fine && s->st.error.empty()) s->st.error = fatal;
        s->st.warning = warning;
        s->running = false;  // (under the lock: a recordTo waiting sees it)
    }
    s->switched.notify_all();
    if (onFinished) onFinished(fine, fine ? warning : fatal);
}

}  // namespace montage
